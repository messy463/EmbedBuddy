#pragma once
#include "common.h"

namespace mwb {
// Evidence-driven offline diagnosis. Input: symptom, platform, category,
// log, code. Does not read a probe, execute code, or call an external model.
json diagnose_evidence(const json& request);
}
