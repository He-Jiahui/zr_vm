#ifndef ZR_VM_LIBRARY_ZRM_HOTPATCH_H
#define ZR_VM_LIBRARY_ZRM_HOTPATCH_H

#include "zr_vm_library/zrm.h"
#include "zr_vm_core/capability_manifest.h"

/** Admit an ExecIR update for the open, currently loaded target archive (not
 * an incoming replacement). The host supplies the loaded identities as in
 * ZrCore_HotPatch_Validate. Opt-in does not waive any Core validation. */
ZR_LIBRARY_API EZrHotPatchCapabilityStatus ZrLibrary_Zrm_ValidateHotPatch(
        const SZrLibrary_ZrmArchive *target, const SZrHotPatchValidationInput *input,
        FZrHotPatchVerifySignature verifySignature, TZrPtr userData,
        SZrValidatedHotPatch *validated, SZrHotPatchDiagnostic *diagnostic);
#endif
