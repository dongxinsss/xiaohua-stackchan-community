// Host test for task_link.h: SHA-256/HMAC vectors, USB pairing line, signed UDP frames.
// Reference values were computed with Python's hashlib/hmac (same as monitor.py signs).
#include "task_link.h"
#include <cassert>
#include <cstdio>
#include <string>

using namespace task_link;

static std::string HexOf(const uint8_t* p, size_t n) {
    std::string s;
    char b[3];
    for (size_t i = 0; i < n; ++i) { std::snprintf(b, sizeof(b), "%02x", p[i]); s += b; }
    return s;
}

int main() {
    uint8_t out[32];
    Sha256 s; s.Update("abc", 3); s.Final(out);
    assert(HexOf(out, 32) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    Sha256 e; e.Final(out);
    assert(HexOf(out, 32) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    // RFC 4231 test case 2.
    HmacSha256(reinterpret_cast<const uint8_t*>("Jefe"), 4, "what do ya want for nothing?", 28, out);
    assert(HexOf(out, 32) == "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");

    // Pairing line.
    KeyLine kl;
    uint8_t key[16];
    auto feed = [&](const std::string& line) {
        bool got = false;
        for (char c : line) got |= kl.Feed(c, key);
        return got;
    };
    assert(feed("SCK1:000102030405060708090a0b0c0d0e0f*B683\n"));
    for (int i = 0; i < 16; ++i) assert(key[i] == i);
    assert(!feed("SCK1:000102030405060708090a0b0c0d0e0f*B684\n"));     // Bad CRC.
    assert(!feed("SCK1:000102030405060708090a0b0c0d0e0*B683\n"));       // Short.
    assert(!feed(std::string(300, 'x') + "\n"));                         // Long junk.
    assert(feed("noise\nSCK1:000102030405060708090a0b0c0d0e0f*B683\n"));  // Recovers.

    const std::string frame = "SC1:W0100015A0100015X0100015*0B13\n";
    const std::string counter = "0000019b3c1a2b00";
    const std::string signed_pkt = "SU1:" + counter + ":3ad9994d1b66a12a:" + frame;
    size_t n = 0;

    UdpAuth auth;
    assert(!auth.paired());
    const char* f = auth.Open(frame.data(), frame.size(), &n);       // Unpaired: plain ok.
    assert(f && n == frame.size());
    assert(!auth.Open(signed_pkt.data(), signed_pkt.size(), &n));    // Unpaired: no key to check.

    for (int i = 0; i < 16; ++i) key[i] = static_cast<uint8_t>(i);
    auth.SetKey(key);
    assert(auth.paired());
    assert(!auth.Open(frame.data(), frame.size(), &n));              // Paired: plain refused.
    f = auth.Open(signed_pkt.data(), signed_pkt.size(), &n);
    assert(f && n == frame.size() && std::string(f, n) == frame);
    assert(!auth.Open(signed_pkt.data(), signed_pkt.size(), &n));    // Replay refused.
    std::string forged = signed_pkt;
    forged[forged.size() - 3] ^= 1;                                  // Tampered frame.
    assert(!auth.Open(forged.data(), forged.size(), &n));
    std::string short_pkt = "SU1:" + counter;
    assert(!auth.Open(short_pkt.data(), short_pkt.size(), &n));

    uint8_t zero[16] = {};
    auth.SetKey(zero);                                               // Unpair.
    assert(!auth.paired() && auth.Open(frame.data(), frame.size(), &n));
    std::puts("PASS: sha256, hmac, pairing line, signed/replayed/forged/plain datagrams");
}
