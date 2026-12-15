#ifndef SIMPLEX_CORE_H_
#define SIMPLEX_CORE_H_

#include <memory>
#include <string>

#include "simplex/frame_crypto.h"
#include "simplex/sx_webrtc.h"

namespace simplex {

const sx_core_api* CoreApi();

std::unique_ptr<MediaCipher> CreateCoreCipher(std::string key);

}

#endif
