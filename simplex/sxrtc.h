#ifndef SIMPLEX_SXRTC_H_
#define SIMPLEX_SXRTC_H_

#include <cstdint>

#include "p2p/base/candidate_pair_interface.h"
#include "simplex/sx_webrtc.h"

namespace simplex {

const sxrtc_api* SxrtcApi();

int64_t SelectedPairPath(const webrtc::CandidatePairInterface& pair);

}

#endif
