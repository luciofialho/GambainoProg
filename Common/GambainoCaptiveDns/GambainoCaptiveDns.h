#ifndef GambainoCaptiveDns_h
#define GambainoCaptiveDns_h
// Captive portal DNS for a setup access point (GambainoWiFi, Povoto): every A query
// gets the AP address, other types an empty answer. Runs on the AsyncUDP task, so
// nothing has to be called from loop().
//
// Not the core DNSServer: it drops queries carrying an EDNS record (ARCount != 0),
// which is how Android asks, so the phone never detected the portal.
#include <Arduino.h>
#include <AsyncUDP.h>

class GambainoCaptiveDns {
public:
  bool start(const IPAddress &ip) {
    address = ip;
    udp.close();
    udp.onPacket([this](AsyncUDPPacket &packet) { reply(packet); });
    return udp.listen(53);
  }
  void stop() { udp.close(); }

private:
  AsyncUDP udp;
  IPAddress address;

  void reply(AsyncUDPPacket &request) {
    const uint8_t *q = request.data();
    const size_t len = request.length();
    if (len < 17 || (q[2] & 0x80) || (q[2] & 0x78)) return;   // short, a response, or not a standard query
    if (q[4] != 0 || q[5] != 1) return;                       // exactly one question

    size_t pos = 12;                                          // question name: labels up to the 0 byte
    while (pos < len && q[pos] != 0) {
      if (q[pos] & 0xC0) return;                              // no compression in a question
      pos += q[pos] + 1;
    }
    const size_t questionEnd = pos + 5;                       // 0 byte + type + class
    if (questionEnd > len) return;
    const uint16_t type = (q[pos + 1] << 8) | q[pos + 2];
    const bool answer = type == 1 || type == 255;             // A or ANY

    const uint8_t header[12] = {q[0], q[1], uint8_t(0x84 | (q[2] & 0x01)), 0x00,   // response, authoritative, RD echoed
                                0, 1, 0, uint8_t(answer ? 1 : 0), 0, 0, 0, 0};
    AsyncUDPMessage message;
    message.write(header, sizeof(header));
    message.write(q + 12, questionEnd - 12);
    if (answer) {
      const uint8_t record[16] = {0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4,          // name at offset 12, A, IN, TTL 60 s
                                  address[0], address[1], address[2], address[3]};
      message.write(record, sizeof(record));
    }
    udp.sendTo(message, request.remoteIP(), request.remotePort());
  }
};

#endif
