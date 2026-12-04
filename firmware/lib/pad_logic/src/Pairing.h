// Pairing window: new bonds are accepted only during the first windowMs
// after power-up (car USB power-cycles the pad on every drive) or while no
// bond exists at all. Outside that, an unknown peer's pairing is rejected;
// already bonded phones reconnect as usual.
//
// Just Works has no MITM protection, so a peer's identity address is the
// only thing that says who it is, and anyone can claim a bonded phone's
// address. A bonded phone that reconnects only re-encrypts with the key it
// already has; a peer that PAIRS again under a known address gets a new key.
// So after the window a known address is trusted only while its key is the
// one the pad recorded (at boot, or when it accepted the bond inside the
// window); a fresh pairing under a known address is treated as a new bond
// and rejected. The genuine phone then pairs again inside the window.
#pragma once

#include "PadTypes.h"

namespace pad {

inline bool acceptNewBond(uint32_t uptimeMs, size_t bondCount, uint32_t windowMs) {
  return bondCount == 0 || uptimeMs < windowMs;
}

enum class PairingVerdict : uint8_t {
  AcceptKnown,  // a known peer with its recorded key: just a reconnect
  AcceptNew,    // a new (or re-made) bond the window allows: record its key
  Reject,       // delete the bond and drop the link
};

// Decides on a finished pairing or encryption.
//   uptimeMs, windowMs  pairing window (see acceptNewBond())
//   otherPeers          other peers the pad knows: bonds in the store, or
//                       addresses it trusted since boot (whichever is
//                       more), not counting this one. A rejected re-pair
//                       deletes a bond but its address stays known, so it
//                       cannot empty the store and reopen pairing.
//   known               this identity address was bonded at boot or
//                       accepted inside the window since
//   sameKey             the link's key equals the one recorded for it
inline PairingVerdict judgePairing(uint32_t uptimeMs, uint32_t windowMs, size_t otherPeers, bool known,
                                   bool sameKey) {
  if (known && sameKey) return PairingVerdict::AcceptKnown;
  if (uptimeMs < windowMs) return PairingVerdict::AcceptNew;
  // After the window: a known address with a new key re-paired, which is
  // exactly what an impostor does. "No bonds at all" only opens pairing for
  // a pad nobody was ever paired with since boot.
  if (known) return PairingVerdict::Reject;
  return otherPeers == 0 ? PairingVerdict::AcceptNew : PairingVerdict::Reject;
}

}  // namespace pad
