// Decode an entry or one natural loop. Every PC is an independent recovery
// point. Values outside the shadow frame and opaque constants force a side exit.
static bool decodeRegion(const Body &body, std::vector<Node> &nodes) {
    const unsigned count = static_cast<unsigned>(body.words.size());
    unsigned begin = body.region - 1, end = count;
    if (begin >= count)
        return false;
    nodes.assign(count, Node{});
    for (auto &n: nodes)
        n.op = Op::Exit;
    if (begin) {
        for (unsigned i = begin; i < count; ++i) {
            auto &w = body.words[i].instruction;
            if (w.operationCode == ZR_INSTRUCTION_ENUM(JUMP) && i + 1 + w.operand.operand2[0] == begin) {
                end = i + 1;
                break;
            }
        }
        if (end == count)
            return false;
    }
    auto valid = [&](unsigned k) { return k < body.constants.size() && !(body.nullConstants & (uint64_t(1) << k)); };
    auto bit = [](unsigned s) { return uint64_t(1) << s; };
    for (unsigned pc = begin; pc < end && pc + 1 < count; ++pc) {
        const auto &w = body.words[pc].instruction;
        Node n{};
        n.dst = w.operandExtra;
        n.a = w.operand.operand1[0];
        n.b = w.operand.operand1[1];
        n.target = pc + 1 + static_cast<int16_t>(n.b);
        switch (w.operationCode) {
            case ZR_INSTRUCTION_ENUM(JUMP):
                n.target = pc + 1 + w.operand.operand2[0];
                if (n.target >= count)
                    return false;
                n.op = Op::Jump;
                nodes[pc] = n;
                continue;
            case ZR_INSTRUCTION_ENUM(KNOWN_VM_CALL):
            case ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL):
            case ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL_LOAD1_U8):
            case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_VM_CALL_NO_ARGS):
                nodes[pc].op = Op::Call;
                continue;
            case ZR_INSTRUCTION_ENUM(RESET_STACK_NULL2):
            case ZR_INSTRUCTION_ENUM(RESET_STACK_NULL):
                if (n.dst >= body.slots || n.a >= body.slots)
                    continue;
                n.op = Op::Reset;
                n.writes = bit(n.dst);
                if (w.operationCode == ZR_INSTRUCTION_ENUM(RESET_STACK_NULL2))
                    n.writes |= bit(n.a);
                nodes[pc] = n;
                continue;
            case ZR_INSTRUCTION_ENUM(GET_MEMBER_SLOT):
            case ZR_INSTRUCTION_ENUM(SET_MEMBER_SLOT):
                if (n.dst >= body.slots || n.a >= body.slots || n.dst == n.a)
                    continue;
                n.op = w.operationCode == ZR_INSTRUCTION_ENUM(GET_MEMBER_SLOT) ? Op::Get : Op::Set;
                if (n.op == Op::Get)
                    n.writes = bit(n.dst);
                else
                    n.reads = bit(n.dst);
                nodes[pc] = n;
                continue;
            case ZR_INSTRUCTION_ENUM(GET_CONSTANT):
                n.op = Op::Constant;
                n.b = w.operand.operand2[0];
                n.literal = true;
                break;
            case ZR_INSTRUCTION_ENUM(GET_STACK):
            case ZR_INSTRUCTION_ENUM(SET_STACK):
                n.op = Op::Copy;
                n.a = w.operand.operand2[0];
                break;
            case ZR_INSTRUCTION_ENUM(ADD_SIGNED_MOD_CONST):
                if (!valid(n.b))
                    continue;
                n.op = Op::AddMod;
                n.extra = n.b;
                n.a = w.operand.operand0[0];
                n.b = w.operand.operand0[1];
                break;
            case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK):
            case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_STACK):
                n.op = w.operationCode == ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK) ? Op::Add : Op::Mul;
                n.a = w.operand.operand0[0];
                n.b = w.operand.operand0[1];
                break;
            case ZR_INSTRUCTION_ENUM(ADD_SIGNED_PLAIN_DEST):
                n.op = Op::Add;
                break;
            case ZR_INSTRUCTION_ENUM(SUB_SIGNED_PLAIN_DEST):
                n.op = Op::Sub;
                break;
            case ZR_INSTRUCTION_ENUM(MUL_SIGNED_PLAIN_DEST):
                n.op = Op::Mul;
                break;
#define BINARY(NAME, KIND)                                                                                             \
    case ZR_INSTRUCTION_ENUM(NAME##_SIGNED_LOAD_CONST):                                                                \
    case ZR_INSTRUCTION_ENUM(NAME##_SIGNED_LOAD_STACK_CONST):                                                          \
        n.extra = w.operand.operand0[1];                                                                               \
        n.a = w.operand.operand0[0];                                                                                   \
        if (n.extra >= body.slots || n.extra == n.a)                                                                   \
            continue;                                                                                                  \
        n.materialize = w.operationCode == ZR_INSTRUCTION_ENUM(NAME##_SIGNED_LOAD_CONST) ? 1 : 2;                      \
        [[fallthrough]];                                                                                               \
    case ZR_INSTRUCTION_ENUM(NAME##_SIGNED_CONST_PLAIN_DEST):                                                          \
    case ZR_INSTRUCTION_ENUM(NAME##_SIGNED_CONST):                                                                     \
        n.literal = true;                                                                                              \
        [[fallthrough]];                                                                                               \
    case ZR_INSTRUCTION_ENUM(NAME##_SIGNED):                                                                           \
        n.op = Op::KIND;                                                                                               \
        break
                BINARY(ADD, Add);
                BINARY(SUB, Sub);
                BINARY(MUL, Mul);
                BINARY(DIV, Div);
                BINARY(MOD, Mod);
#undef BINARY
            case ZR_INSTRUCTION_ENUM(BITWISE_XOR):
                n.op = Op::Xor;
                break;
            case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED_CONST):
                n.literal = true;
                [[fallthrough]];
            case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED):
                n.op = Op::Gt;
                break;
            case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_EQUAL_SIGNED_CONST):
                n.literal = true;
                n.op = Op::Ge;
                break;
            case ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED):
                n.op = Op::Le;
                break;
            case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED_CONST):
                n.literal = true;
                [[fallthrough]];
            case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED):
                n.op = Op::Ne;
                break;
            default:
                continue;
        }
        if (n.dst >= body.slots)
            continue;
        if (n.op >= Op::Gt) {
            if (n.target >= count)
                return false;
            n.b = n.a;
            n.a = n.dst;
        } else
            n.writes = bit(n.dst);
        if (n.materialize)
            n.writes |= bit(n.extra);
        if (n.op != Op::Constant) {
            if (n.a >= body.slots)
                continue;
            n.reads = bit(n.a);
        }
        if (n.literal) {
            if (!valid(n.b))
                continue;
        } else if (n.op != Op::Copy) {
            if (n.b >= body.slots)
                continue;
            n.reads |= bit(n.b);
        }
        nodes[pc] = n;
    }
    return nodes[begin].op != Op::Exit && nodes[begin].op != Op::Call;
}
