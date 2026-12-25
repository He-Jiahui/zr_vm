#include "tiered_bridge.h"
#if ZR_VM_JIT_HAS_ORC
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include "tiered_internal.hpp"

namespace zrjit {
    using Clock = std::chrono::steady_clock;
    using Status = EZrExecutionBackendStatus;
    using Diagnostic = SZrExecutionBackendDiagnostic;
    using Info = SZrExecutionBackendCodeInfo;
    constexpr auto success = ZR_EXECUTION_BACKEND_STATUS_OK;
    constexpr auto unsupported = ZR_EXECUTION_BACKEND_STATUS_UNSUPPORTED_OPERATION;
    constexpr auto operations = ZR_EXECUTION_BACKEND_OPERATION_TYPED_SCALAR | ZR_EXECUTION_BACKEND_OPERATION_CONTROL |
                                ZR_EXECUTION_BACKEND_OPERATION_SIMPLE_MEMBER;
    constexpr auto maps = ZR_EXECUTION_BACKEND_MAP_ROOTS | ZR_EXECUTION_BACKEND_MAP_EH |
                          ZR_EXECUTION_BACKEND_MAP_DEBUG | ZR_EXECUTION_BACKEND_MAP_DEOPT;
    static std::atomic<uint64_t> nextService{1};
    static uint64_t micros(Clock::time_point start) {
        return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
    }
    // A version owns exactly one service lease. Every invocation holds a strong
    // reference until native execution returns. Retirement withdraws the version
    // before the final reference releases its code and maps.
    struct Version {
        SZrExecutionBackendService *service;
        SZrExecutionCompileTicket ticket{};
        SZrExecutionCodeHandle lease{};
        TZrNativePtr entry = 0;
        std::vector<uint64_t> masks;
        uint64_t literalMask = 0;
        uint64_t shape = 0, target = 0;
        explicit Version(SZrExecutionBackendService *s) : service(s) {}
        Version(const Version &) = delete;
        ~Version() {
            if (lease.leased)
                ZrCore_ExecutionBackendService_ReleaseCode(service, &lease, nullptr);
        }
        Status publish() {
            auto result = ZrCore_ExecutionBackendService_Publish(service, &ticket, nullptr);
            if (result == success)
                result = ZrCore_ExecutionBackendService_AcquireCode(service, &ticket, &lease, nullptr);
            if (result == success)
                result = ZrCore_ExecutionBackendService_LookupEntry(service, &lease, &entry, nullptr);
            if (result != success)
                ZrCore_ExecutionBackendService_Withdraw(service, &ticket);
            return result;
        }
    };
    struct SZrMethodDesc {
        std::shared_ptr<const Body> body;
        std::shared_ptr<Version> active;
        std::vector<uint64_t> edges;
        unsigned token = 0, tier = 0;
        uint64_t calls = 0, backedges = 0, lastUse = 0;
        std::vector<unsigned> branches;
        unsigned retries = 0;
        uint64_t shape = 0, target = 0, observations = 0, shapeHits = 0, targetHits = 0;
        uint64_t runs = 0, faults = 0, work = 0, skipUntil = 0;
        bool queued = false, invalid = false;
        Status failure = success;
    };
    struct Job {
        std::shared_ptr<SZrMethodDesc> method;
        CompileInput input;
        Clock::time_point queued;
    };
    // ProcessTicket is synchronous on a compiler thread. Its scalar request never
    // transports pointers. Hold the immutable input through the callback only.
    static thread_local const Job *currentJob = nullptr;
    struct Runtime {
        SZrJitOptions options;
        SZrJitStats stats{};
        SZrExecutionBackendService service{};
        SZrExecutionBackendRegistrationRecord registration{};
        std::vector<SZrExecutionCompileJob> jobs;
        std::vector<SZrExecutionCodeRecord> records;
        std::mutex mutex, codeMutex;
        std::condition_variable wake;
        std::deque<Job> queue;
        std::unordered_map<uint64_t, std::shared_ptr<SZrMethodDesc>> methods;
        // Hash only on cache misses. Address bits select a bucket, never prove identity.
        std::shared_ptr<SZrMethodDesc> cache[64];
        std::vector<std::thread> workers;
        std::once_flag startup;
        std::unique_ptr<Compiler> compiler;
        std::unordered_map<uint64_t, std::unique_ptr<NativeCode>> codes;
        uint64_t bytes = 0, domain, tick = 0;
        std::atomic<uint64_t> skipped{0};
        unsigned nextToken = 1;
        bool stopping = false, registered = false, collect = false;

        explicit Runtime(const SZrJitOptions &o, uint64_t id) :
            options(o), jobs(1024 + o.queueCapacity), records(jobs.size()), domain(id) {}
        ~Runtime() {
            {
                std::lock_guard<std::mutex> lock(mutex);
                stopping = true;
                queue.clear();
            }
            wake.notify_all();
            for (auto &worker: workers)
                worker.join();
            for (auto &slot: cache)
                slot.reset();
            methods.clear();
            if (service.magic) {
                ZrCore_ExecutionBackendService_Shutdown(&service, nullptr);
                ZrCore_ExecutionBackendService_FinalizeShutdown(&service, nullptr);
                ZrCore_ExecutionBackendService_Deinit(&service);
            }
        }
        static Status compile(const SZrExecutionBackendCompileInvocation *inv, void *user, Info *out, Diagnostic *) {
            try {
                auto &r = *static_cast<Runtime *>(user);
                const auto &req = inv->request;
                if (!currentJob || currentJob->method->token != req.contract.targetToken ||
                    currentJob->input.body->hash != req.immutableIrHash)
                    return unsupported;
                auto code = r.compiler->compile(currentJob->input, req.contract, inv->ticket.ticketId);
                if (!code)
                    return unsupported;
                auto size = code->bytes;
                auto id = inv->ticket.ticketId;
                auto pcHash =
                        digest(code->resumePcs.data(), code->resumePcs.size() * sizeof(uint32_t), req.immutableIrHash);
                {
                    std::lock_guard<std::mutex> lock(r.codeMutex);
                    if (size > r.options.codeBudget - r.bytes)
                        return ZR_EXECUTION_BACKEND_STATUS_CAPACITY;
                    r.codes.emplace(id, std::move(code));
                    r.bytes += size;
                }
                out->magic = req.magic;
                out->schemaVersion = req.schemaVersion;
                out->generationKey = req.generationKey;
                out->contract = req.contract;
                out->immutableIrHash = req.immutableIrHash;
                out->compileInputHash = req.compileInputHash;
                out->codeIdentity = id;
                out->codeSize = size;
                out->mapRegistrationFlags = maps;
                // Leaf-only code has empty managed root and handler sets. Every
                // exit spills into the shadow slots before transferring to ExecBC.
                out->rootMapHash = digest("no-roots", 8);
                out->ehMapHash = digest("no-eh", 5);
                out->debugMapHash = pcHash;
                out->deoptMapHash = digest(&pcHash, sizeof pcHash, req.contract.layoutHash);
                return success;
            } catch (...) {
                return ZR_EXECUTION_BACKEND_STATUS_COMPILE_FAILED;
            }
        }
        static Status lookup(const Info *info, TZrNativePtr *entry, void *user, Diagnostic *) {
            auto &r = *static_cast<Runtime *>(user);
            std::lock_guard<std::mutex> lock(r.codeMutex);
            auto it = r.codes.find(info->codeIdentity);
            if (it == r.codes.end())
                return ZR_EXECUTION_BACKEND_STATUS_CODE_NOT_FOUND;
            *entry = it->second->address;
            return success;
        }
        static Status retire(const Info *info, void *user, Diagnostic *) {
            auto &r = *static_cast<Runtime *>(user);
            std::unique_ptr<NativeCode> retired;
            {
                std::lock_guard<std::mutex> lock(r.codeMutex);
                auto it = r.codes.find(info->codeIdentity);
                if (it == r.codes.end())
                    return ZR_EXECUTION_BACKEND_STATUS_CODE_NOT_FOUND;
                retired = std::move(it->second);
                r.bytes -= retired->bytes;
                r.codes.erase(it);
            }
            return success;
        }
        void startCompiler() {
            compiler = std::make_unique<Compiler>();
            if (!compiler->engine)
                return;
            SZrExecutionBackendDescriptor d{};
            d.magic = ZR_EXECUTION_BACKEND_MAGIC;
            d.schemaVersion = ZR_EXECUTION_BACKEND_SCHEMA_VERSION;
            d.target.kind = d.backendKind = ZR_EXECUTION_BACKEND_TARGET_HOST_JIT;
            d.target.schemaVersion = d.schemaVersion;
            d.target.abiVersion = ZR_EXECUTION_CONTRACT_ABI_VERSION;
            d.target.targetTripleHash = compiler->triple;
            d.target.layoutHash = compiler->layout;
            d.target.capabilityHash = operations;
            d.supportedOperations = operations;
            d.userData = this;
            d.vtable.queryTarget = [](const SZrExecutionBackendTarget *t, uint32_t mask, void *u, Diagnostic *) {
                auto &compiler = *static_cast<Runtime *>(u)->compiler;
                return t->abiVersion == ZR_EXECUTION_CONTRACT_ABI_VERSION && t->targetTripleHash == compiler.triple &&
                                       t->layoutHash == compiler.layout && !(mask & ~operations)
                               ? success
                               : unsupported;
            };
            d.vtable.compileAsync = compile;
            d.vtable.lookupEntry = lookup;
            d.vtable.retire = retire;
            d.vtable.unregisterMaps = [](const Info *, void *, Diagnostic *) { return success; };
            d.vtable.destroy = [](void *) {};
            SZrExecutionBackendRegistration reg{};
            registered = ZrCore_ExecutionBackendService_Register(&service, &d, &reg, nullptr) == success;
        }
        Status build(Job &job, SZrExecutionCompileTicket &ticket) {
            std::call_once(startup, [this] { startCompiler(); });
            if (!registered)
                return ZR_EXECUTION_BACKEND_STATUS_BACKEND_UNAVAILABLE;
            const auto &body = *job.input.body;
            SZrExecutionCompileRequest req{};
            req.magic = ZR_EXECUTION_BACKEND_MAGIC;
            req.schemaVersion = ZR_EXECUTION_BACKEND_SCHEMA_VERSION;
            req.flags = ZR_EXECUTION_BACKEND_REQUEST_FLAG_IMMUTABLE_INPUT |
                        ZR_EXECUTION_BACKEND_REQUEST_FLAG_REQUIRE_MACHINE_CODE;
            req.requestedTarget = ZR_EXECUTION_BACKEND_TARGET_HOST_JIT;
            req.generationKey = {domain, body.module, body.generation, registration.registrationIdentity};
            auto &c = req.contract;
            c.schemaVersion = ZR_EXECUTION_CONTRACT_SCHEMA_VERSION;
            c.abiVersion = ZR_EXECUTION_CONTRACT_ABI_VERSION;
            c.logicalVersion = ZR_EXECUTION_CONTRACT_LOGICAL_VERSION;
            c.generation = body.generation;
            c.moduleHash = body.module;
            c.signatureHash = body.signature;
            c.targetToken = job.method->token;
            c.layoutHash = compiler->layout;
            c.requiredCapabilities = ZR_EXECUTION_CAPABILITY_ARITHMETIC;
            c.declaredEffects = ZR_EXECUTION_EFFECT_THROW;
            req.immutableIrHash = body.hash;
            req.compileInputHash = digest(job.input.profile.data(), job.input.profile.size() * sizeof(uint64_t),
                                          digest(&job.input.tier, sizeof(job.input.tier), body.hash));
            req.compileInputHash = digest(&job.input.shape, sizeof(job.input.shape), req.compileInputHash);
            req.compileInputHash = digest(&job.input.target, sizeof(job.input.target), req.compileInputHash);
            req.sourceId = job.method->token;
            req.instructionId = 1;
            req.requiredOperations =
                    ZR_EXECUTION_BACKEND_OPERATION_TYPED_SCALAR | ZR_EXECUTION_BACKEND_OPERATION_CONTROL;
            if (body.region) {
                c.requiredCapabilities |= ZR_EXECUTION_CAPABILITY_MEMORY;
                c.declaredEffects |= ZR_EXECUTION_EFFECT_READ_MEMORY | ZR_EXECUTION_EFFECT_WRITE_MEMORY;
                req.requiredOperations |= ZR_EXECUTION_BACKEND_OPERATION_SIMPLE_MEMBER;
            }
            req.requiredMapFlags = maps;
            auto result = ZrCore_ExecutionBackendService_CompileAsync(&service, &req, &ticket, nullptr);
            if (result != ZR_EXECUTION_BACKEND_STATUS_PENDING)
                return result;
            currentJob = &job;
            result = ZrCore_ExecutionBackendService_ProcessTicket(&service, &ticket, nullptr);
            currentJob = nullptr;
            return result;
        }
        void run() {
            for (;;) {
                Job job;
                {
                    std::unique_lock<std::mutex> lock(mutex);
                    wake.wait(lock, [&] { return stopping || !queue.empty() || collect; });
                    if (stopping)
                        return;
                    collect = false;
                    if (!queue.empty()) {
                        job = std::move(queue.front());
                        queue.pop_front();
                    }
                }
                uint32_t count = 0;
                ZrCore_ExecutionBackendService_CollectRetired(&service, &count, nullptr);
                if (!job.method)
                    continue;
                auto start = Clock::now();
                std::shared_ptr<Version> version;
                Status result;
                try {
                    version = std::make_shared<Version>(&service);
                    result = build(job, version->ticket);
                } catch (...) {
                    result = ZR_EXECUTION_BACKEND_STATUS_COMPILE_FAILED;
                }
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    auto &method = *job.method;
                    auto tier = job.input.tier;
                    method.queued = false;
                    stats.compileMicros[tier] += micros(start);
                    stats.queueWaitMicros +=
                            std::chrono::duration_cast<std::chrono::microseconds>(start - job.queued).count();
                    if (method.invalid || stopping) {
                        if (result == success)
                            ZrCore_ExecutionBackendService_Withdraw(&service, &version->ticket);
                        collect = true;
                        continue;
                    }
                    if (result == success) {
                        {
                            std::lock_guard<std::mutex> codeLock(codeMutex);
                            auto found = codes.find(version->ticket.ticketId);
                            if (found == codes.end())
                                result = ZR_EXECUTION_BACKEND_STATUS_CODE_NOT_FOUND;
                            else {
                                version->masks = std::move(found->second->frameMasks);
                                version->literalMask = found->second->literalMask;
                            }
                        }
                        version->shape = job.input.shape;
                        version->target = job.input.target;
                        if (result == success)
                            result = version->publish();
                    }
                    if (result == success) {
                        method.active = std::move(version);
                        method.tier = tier;
                        ++stats.published[tier];
                        if (tier)
                            stats.promotionMicros += micros(job.queued);
                    } else {
                        if (result == ZR_EXECUTION_BACKEND_STATUS_CAPACITY && method.retries < 2 && evict(&method)) {
                            ++method.retries;
                            try {
                                schedule(job.method, tier);
                            } catch (...) {
                                method.failure = result;
                            }
                        } else
                            method.failure = result;
                        ++stats.failures;
                    }
                }
                ZrCore_ExecutionBackendService_CollectRetired(&service, &count, nullptr);
            }
        }
        bool evict(const SZrMethodDesc *keep) {
            auto victim = methods.end();
            for (auto it = methods.begin(); it != methods.end(); ++it) {
                auto &candidate = *it->second;
                if (&candidate == keep || candidate.queued || (candidate.active && candidate.active.use_count() != 1))
                    continue;
                if (keep && !candidate.active)
                    continue;
                if (victim == methods.end() || candidate.lastUse < victim->second->lastUse)
                    victim = it;
            }
            if (victim == methods.end())
                return false;
            auto &m = *victim->second;
            m.invalid = true;
            if (m.active) {
                ZrCore_ExecutionBackendService_Withdraw(&service, &m.active->ticket);
                m.active.reset();
                collect = true;
                wake.notify_one();
            }
            for (auto &slot: cache)
                if (slot == victim->second)
                    slot.reset();
            methods.erase(victim);
            ++stats.cacheEvictions;
            return true;
        }
        void schedule(const std::shared_ptr<SZrMethodDesc> &m, unsigned tier) {
            if (m->queued || m->failure != success || m->invalid)
                return;
            if (queue.size() >= options.queueCapacity) {
                ++stats.rejected;
                return;
            }
            Job job{};
            job.method = m;
            job.input.tier = tier;
            job.input.body = m->body;
            if (tier) {
                job.input.profile = m->edges;
                if (m->observations && m->shapeHits == m->observations)
                    job.input.shape = m->shape;
                if (m->observations && m->targetHits == m->observations)
                    job.input.target = m->target;
            }
            job.queued = Clock::now();
            if (tier || m->body->region > 1)
                queue.push_front(std::move(job));
            else
                queue.push_back(std::move(job));
            ++stats.submitted[tier];
            m->queued = true;
            wake.notify_one();
        }
        std::shared_ptr<SZrMethodDesc> resolve(SZrJitBodyView v, SZrJitExecutionContext *ctx) {
            auto wordsSize = v.length * sizeof(TZrInstruction), literalsSize = v.constantCount * sizeof(int64_t);
            const uint64_t all = v.constantCount == 64 ? UINT64_MAX : (uint64_t(1) << v.constantCount) - 1;
            auto matches = [&](const SZrMethodDesc &method) {
                const auto &body = *method.body;
                if (body.requestedRegion != v.region || body.words.size() != v.length ||
                    body.constants.size() != v.constantCount || body.slots != v.slots ||
                    body.parameters != v.parameters || body.symbol != v.symbol ||
                    body.module != (v.module ? v.module : 1) || body.generation != (v.generation ? v.generation : 1) ||
                    body.signature != (v.signature ? v.signature : body.hash) ||
                    std::memcmp(body.words.data(), v.words, wordsSize))
                    return false;
                if (v.constants || !v.constantCount)
                    return body.nullConstants == v.nullConstants &&
                           (!literalsSize || !std::memcmp(body.constants.data(), v.constants, literalsSize));
                // Only embedded integer constants can affect an active version.
                // Non-integer operands always exit at their original PC.
                if (method.active || method.queued) {
                    auto mask = method.active ? method.active->literalMask : all & ~body.nullConstants;
                    return !mask || ctx->literals(ctx->frame, mask, body.constants.data(), nullptr, nullptr);
                }
                return false;
            };
            auto address = reinterpret_cast<uintptr_t>(v.words);
            const unsigned bucket = ((address >> 4) ^ (address >> 11) ^ v.region ^ v.length) & 31;
            auto &recent = cache[2 * bucket];
            auto &alternate = cache[2 * bucket + 1];
            if (recent && matches(*recent))
                return recent;
            if (alternate && matches(*alternate))
                return alternate;
            TZrInt64 snapshot[ZR_JIT_MAX_CONSTANTS];
            if (v.constantCount && !v.constants) {
                if (!ctx->literals(ctx->frame, all, nullptr, snapshot, &v.nullConstants))
                    return {};
                v.constants = snapshot;
            }
            alternate = recent;
            uint64_t metadata[] = {v.module, v.generation, v.signature, v.nullConstants, v.symbol,
                                   v.slots,  v.parameters, v.length,    v.constantCount, v.region};
            auto hash =
                    digest(v.constants, literalsSize, digest(v.words, wordsSize, digest(metadata, sizeof metadata)));
            auto found = methods.find(hash);
            if (found != methods.end()) {
                if (!matches(*found->second))
                    return {};
                recent = found->second;
                return recent;
            }
            if (!nextToken || (methods.size() >= 1024 && !evict(nullptr))) {
                ++stats.rejected;
                return {};
            }
            auto body = std::make_shared<Body>();
            body->module = v.module ? v.module : 1;
            body->generation = v.generation ? v.generation : 1;
            body->signature = v.signature ? v.signature : hash;
            body->symbol = v.symbol;
            body->requestedRegion = body->region = v.region;
            if (!v.region && v.parameters) {
                for (unsigned i = 0; i < v.length && !body->region; ++i) {
                    switch (v.words[i].instruction.operationCode) {
                        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_MOD_CONST):
                        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK):
                        case ZR_INSTRUCTION_ENUM(BITWISE_XOR):
                        case ZR_INSTRUCTION_ENUM(MOD_SIGNED):
                        case ZR_INSTRUCTION_ENUM(MOD_SIGNED_CONST):
                        case ZR_INSTRUCTION_ENUM(MOD_SIGNED_CONST_PLAIN_DEST):
                        case ZR_INSTRUCTION_ENUM(DIV_SIGNED):
                        case ZR_INSTRUCTION_ENUM(DIV_SIGNED_CONST):
                        case ZR_INSTRUCTION_ENUM(DIV_SIGNED_CONST_PLAIN_DEST):
                            body->region = 1;
                            break;
                        default:
                            break;
                    }
                }
            }
            body->hash = hash;
            body->nullConstants = v.nullConstants;
            body->parameters = v.parameters;
            body->slots = v.slots;
            body->words.assign(v.words, v.words + v.length);
            if (v.constantCount)
                body->constants.assign(v.constants, v.constants + v.constantCount);
            auto m = std::make_shared<SZrMethodDesc>();
            m->body = body;
            m->token = nextToken++;
            m->edges.resize(v.length * 2);
            for (unsigned pc = 0; pc < v.length; ++pc) {
                switch (v.words[pc].instruction.operationCode) {
                    case ZR_INSTRUCTION_ENUM(JUMP):
                    case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED):
                    case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED_CONST):
                    case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_EQUAL_SIGNED_CONST):
                    case ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED):
                    case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED):
                    case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED_CONST):
                        m->branches.push_back(pc);
                        break;
                    default:
                        break;
                }
            }
            methods.emplace(hash, m);
            recent = m;
            return m;
        }
        bool dispatch(const SZrJitBodyView &view, SZrJitExecutionContext *ctx, SZrJitExitState *out) {
            std::unique_lock<std::mutex> lock(mutex);
            auto m = resolve(view, ctx);
            if (!m || m->invalid || stopping || (m->body->region && !ctx->field)) {
                return false;
            }
            m->lastUse = ++tick;
            if (!m->active) {
                if (m->failure == success)
                    ++stats.pending;
                else
                    ++stats.unsupported;
                if (ctx->entryKind != ZR_JIT_POLL_RESUME && ctx->entryKind != ZR_JIT_CALL_RESUME)
                    schedule(m, 0);
                return false;
            }
            if (tick < m->skipUntil && ctx->entryKind != ZR_JIT_POLL_RESUME) {
                ++stats.unsupported;
                return false;
            }
            auto version = m->active;
            if (version->target && ctx->callTarget && version->target != ctx->callTarget)
                return false;
            ctx->expectedShape = version->shape;
            auto tier = m->tier;
            lock.unlock();
            if (ctx->prepare && !ctx->prepare(ctx, version->masks[ctx->startPc]))
                return false;
            static thread_local uint64_t edges[ZR_JIT_MAX_WORDS * 2];
            if (!tier) {
                for (auto i: m->branches)
                    edges[2 * i] = edges[2 * i + 1] = 0;
                ctx->edges = edges;
            }
            auto reason = reinterpret_cast<FZrJitEntry>(version->entry)(ctx, out);
            ctx->edges = nullptr;
            version.reset();
            lock.lock();
            if (m->invalid || tier != m->tier) {
                collect = true;
                wake.notify_one();
            }
            out->kind = reason;
            ++stats.calls[tier];
            stats.tierInstructions[tier] += out->executed;
            stats.fieldHits += ctx->fieldHits;
            stats.fieldMisses += ctx->fieldMisses;
            if (out->executed) {
                stats.osrEntries += ctx->entryKind == ZR_JIT_LOOP;
                stats.nativeResumes += ctx->entryKind == ZR_JIT_POLL_RESUME;
                stats.callResumes += ctx->entryKind == ZR_JIT_CALL_RESUME;
            }
            stats.nativeInstructions += out->executed;
            if (reason == ZR_JIT_RESUME_INTERPRETER)
                ++stats.guardExits;
            if (reason == ZR_JIT_SAFEPOINT)
                ++stats.polls;
            if (m->body->region && ctx->entryKind != ZR_JIT_POLL_RESUME) {
                ++m->runs;
                m->faults += reason == ZR_JIT_RESUME_INTERPRETER || !out->executed;
                m->work += out->executed;
                // Cool down short, frequently failing slices, but retry after
                // the surrounding code has had time to change its input mix.
                if (m->runs == 256) {
                    if (m->faults >= 32 && m->work < 256 * 24)
                        m->skipUntil = tick + 8192;
                    m->runs = m->work = m->faults = 0;
                }
            }
            if (!tier && !m->invalid && !m->tier) {
                if (!m->observations++) {
                    m->shape = ctx->receiverShape;
                    m->target = ctx->callTarget;
                }
                m->shapeHits += m->shape == ctx->receiverShape;
                m->targetHits += m->target == ctx->callTarget;
                for (auto i: m->branches) {
                    m->edges[2 * i] += edges[2 * i];
                    m->edges[2 * i + 1] += edges[2 * i + 1];
                    stats.branches += edges[2 * i] + edges[2 * i + 1];
                    if (static_cast<int16_t>(view.words[i].instruction.operand.operand1[1]) < 0) {
                        stats.backedges += edges[2 * i];
                        m->backedges += edges[2 * i];
                    }
                }
                if (ctx->entryKind == ZR_JIT_METHOD)
                    ++m->calls;
                if ((m->calls >= options.threshold || m->backedges >= 1024) && options.mode == ZR_JIT_TIERED) {
                    try {
                        schedule(m, 1);
                    } catch (...) {
                        ++stats.rejected;
                    }
                }
            }
            return true;
        }
    };
} // namespace zrjit
using namespace zrjit;
TZrPtr zr_tiered_create(const SZrJitOptions *options, uint64_t domain) {
    try {
        auto r = std::make_unique<Runtime>(*options, domain);
        if (ZrCore_ExecutionBackendService_Init(&r->service, nextService.fetch_add(1), &r->registration, 1,
                                                r->jobs.data(), static_cast<uint32_t>(r->jobs.size()),
                                                r->records.data(), static_cast<uint32_t>(r->records.size()), nullptr,
                                                nullptr, nullptr) != success)
            return nullptr;
        for (unsigned i = 0; i < options->workers; ++i)
            r->workers.emplace_back(&Runtime::run, r.get());
        return r.release();
    } catch (...) {
        return nullptr;
    }
}
void zr_tiered_account(TZrPtr runtime, TZrUInt64 interpreted) {
    auto &r = *static_cast<Runtime *>(runtime);
    std::lock_guard<std::mutex> lock(r.mutex);
    r.stats.interpretedInstructions += interpreted;
}
void zr_tiered_skip(TZrPtr runtime) {
    static_cast<Runtime *>(runtime)->skipped.fetch_add(1, std::memory_order_relaxed);
}
void zr_tiered_flush(TZrPtr runtime) {
    auto &r = *static_cast<Runtime *>(runtime);
    std::lock_guard<std::mutex> lock(r.mutex);
    r.queue.clear();
    for (auto &slot: r.cache)
        slot.reset();
    for (auto &pair: r.methods) {
        auto &method = *pair.second;
        method.invalid = true;
        if (method.active) {
            ZrCore_ExecutionBackendService_Withdraw(&r.service, &method.active->ticket);
            method.active.reset();
        }
    }
    r.methods.clear();
    r.collect = true;
    r.wake.notify_one();
}
void zr_tiered_destroy(TZrPtr runtime) { delete static_cast<Runtime *>(runtime); }
TZrBool zr_tiered_dispatch(TZrPtr runtime, const SZrJitBodyView *view, SZrJitExecutionContext *ctx,
                           SZrJitExitState *out) {
    if (!runtime || !view || !ctx || !out || !ctx->fuel || ctx->abi != ZR_JIT_ENTRY_ABI || !view->words ||
        !view->length || ctx->startPc >= view->length || view->region > view->length || (view->region && !ctx->field) ||
        view->length > ZR_JIT_MAX_WORDS || view->slots > ZR_JIT_MAX_SLOTS ||
        view->constantCount > ZR_JIT_MAX_CONSTANTS || (view->constantCount && !view->constants && !ctx->literals))
        return ZR_FALSE;
    *out = {};
    try {
        return static_cast<Runtime *>(runtime)->dispatch(*view, ctx, out);
    } catch (...) {
        // Generated code only invokes non-throwing helpers. A host failure
        // after return must preserve already committed field writes.
        return out->executed ? ZR_TRUE : ZR_FALSE;
    }
}
TZrBool zr_tiered_stats(TZrPtr runtime, SZrJitStats *stats) {
    auto &r = *static_cast<Runtime *>(runtime);
    std::scoped_lock lock(r.mutex, r.codeMutex);
    *stats = r.stats;
    stats->codeBytes = r.bytes;
    stats->fallbacks = r.skipped.load(std::memory_order_relaxed);
    return ZR_TRUE;
}
TZrBool zr_tiered_invalidate(TZrPtr runtime, uint64_t module, uint64_t generation) {
    auto &r = *static_cast<Runtime *>(runtime);
    std::lock_guard<std::mutex> lock(r.mutex);
    SZrExecutionGenerationKey key{r.domain, module, generation, 1};
    if (ZrCore_ExecutionBackendService_InvalidateGeneration(&r.service, &key, nullptr) != success)
        return ZR_FALSE;
    for (auto it = r.methods.begin(); it != r.methods.end();) {
        auto &m = *it->second;
        if (m.body->module == module && m.body->generation == generation) {
            m.invalid = true;
            m.active.reset();
            for (auto &slot: r.cache)
                if (slot == it->second)
                    slot.reset();
            it = r.methods.erase(it);
        } else
            ++it;
    }
    r.collect = true;
    r.wake.notify_one();
    return ZR_TRUE;
}
#endif
