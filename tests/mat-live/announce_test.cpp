// Exercise the same ANNOUNCE parser, MAT profile selection and response headers
// as cmd_announce. The optional loopback peer serves a real Moonlight handshake.
#include <boost/asio.hpp>
#include "../../src/spatial_transport/mat_announce.h"
#include <iostream>
#include <memory>

using boost::asio::ip::tcp;
using spatial_audio::require;

static std::string reply(std::string wire, spatial_transport::LiveSession &live, bool &finished) {
  RTSP_MESSAGE request {};
  require(parseRtspMessage(&request, wire.data(), static_cast<int>(wire.size())) == 0, "RTSP parse");
  struct Cleanup { RTSP_MESSAGE &request; ~Cleanup() { freeMessage(&request); } } cleanup { request };
  const std::string_view command(request.message.request.command);
  std::string sequence = std::to_string(request.sequenceNumber);
  OPTION_ITEM seq {}, length {};
  seq.option = const_cast<char *>("CSeq");
  seq.content = sequence.data();
  seq.next = &length;
  int status = 200;
  const char *reason = "OK";
  std::string payload, extra;
  bool selected = false;
  if (command == "ANNOUNCE") {
    rtsp_stream::announce_args_t args;
    std::string_view body(request.payload, request.payloadLength);
    if (auto error = rtsp_stream::parse_announce_arguments(body, args)) { status = 400; reason = error; }
    else {
      args.try_emplace("x-ml-audio.codec", "opus");
      if (auto error = rtsp_stream::select_mat_audio(args, &live, true, false)) { status = 415; reason = error; }
      else selected = args.at("x-ml-audio.codec") == MAT_LIVE_NAME;
    }
  } else if (command == "DESCRIBE") {
    payload = "v=0\r\na=x-ss-general.encryptionSupported:1\r\n" + spatial_transport::describe_live(live);
  } else if (command == "SETUP") {
    std::string_view target(request.message.request.target);
    auto port = target.find("audio") != target.npos ? "53000" : target.find("video") != target.npos ? "52998" : "52999";
    extra = std::string("Session: mat-test\r\nTransport: server_port=") + port +
      "\r\nX-SS-Connect-Data: 123\r\nX-SS-Ping-Payload: 0123456789abcdef\r\n";
  } else if (command == "PLAY") {
    std::string_view target(request.message.request.target);
    finished = target == "/" || target.ends_with("/") || target.find("audio") != target.npos;
  } else require(command == "OPTIONS", "unexpected RTSP method");
  rtsp_stream::mat_live_response_headers_t mat(selected ? &live : nullptr);
  std::string lengthText = std::to_string(payload.size());
  length.option = const_cast<char *>("Content-Length"); length.content = lengthText.data();
  mat.attach(seq);
  RTSP_MESSAGE response {};
  createRtspResponse(&response, nullptr, 0, const_cast<char *>("RTSP/1.0"), status, const_cast<char *>(reason),
                     request.sequenceNumber, &seq, payload.data(), static_cast<int>(payload.size()));
  int bytes = 0;
  std::unique_ptr<char, decltype(&free)> serialized(serializeRtspMessage(&response, &bytes), free);
  require(serialized != nullptr, "RTSP response serialization");
  std::string result(serialized.get(), bytes);
  result.insert(result.find("\r\n") + 2, extra);
  return result;
}

int main(int argc, char **argv) {
  try {
    spatial_transport::LiveSession live;
    live.profile = {7, 9}; live.ssrc = 123456; live.recovery_supported = true;
    bool finished = false;
    if (argc == 2 && std::string_view(argv[1]) == "--loopback") {
      boost::asio::io_context io;
      tcp::acceptor listener(io, {boost::asio::ip::address_v4::loopback(), 0});
      std::cout << listener.local_endpoint().port() << std::endl;
      while (!finished) {
        tcp::socket peer(io); listener.accept(peer);
        std::string wire;
        auto body = boost::asio::read_until(peer, boost::asio::dynamic_buffer(wire, 65536), "\r\n\r\n");
        auto start = wire.find("Content-length: ");
        if (start != wire.npos) {
          auto size = std::stoul(wire.substr(start + 16));
          if (body + size > wire.size()) boost::asio::read(peer, boost::asio::dynamic_buffer(wire, 65536),
              boost::asio::transfer_exactly(body + size - wire.size()));
        }
        boost::asio::write(peer, boost::asio::buffer(reply(wire, live, finished)));
      }
      return 0;
    }
    auto negotiate = [&](std::string codec, std::string fields) {
      auto body = "s=client\r\na=x-ml-audio.codec:" + codec + "\r\n" + fields;
      return reply("ANNOUNCE / RTSP/1.0\r\nCSeq: 3\r\nContent-length: " + std::to_string(body.size()) +
                   "\r\n\r\n" + body, live, finished);
    };
    std::string liveFields = "a=x-ml-audio.mat-live:1\r\na=x-ml-audio.mat-live-carrier:" MAT_CARRIER
      "\r\na=x-ml-audio.mat-live-clock:" MAT_CLOCK "\r\na=x-ml-audio.mat-live-crypto:" MAT_LIVE_CRYPTO
      "\r\na=x-ml-audio.mat-live-epoch:7\r\na=x-ml-audio.mat-live-domain:9\r\na=x-ml-audio.mat-live-recovery:2\r\n";
    std::string pause = "a=x-ml-audio.mat-background-pause:1\r\n";
    auto accepted = negotiate(MAT_LIVE_NAME, liveFields + pause);
    require(accepted.starts_with("RTSP/1.0 200") && accepted.find("X-SS-Mat-Background-Pause: 1\r\n") != accepted.npos, "new/new confirmation");
    auto legacy = negotiate(MAT_LIVE_NAME, liveFields);
    require(legacy.starts_with("RTSP/1.0 200") && legacy.find("X-SS-Mat-Background-Pause") == legacy.npos, "legacy confirmation");
    require(negotiate(MAT_LIVE_NAME, liveFields + pause + pause).starts_with("RTSP/1.0 400"), "duplicate background selection");
    require(negotiate(MAT_LIVE_NAME, liveFields + pause + "a=x-ml-audio.mat-sha:1\r\n").starts_with("RTSP/1.0 415"), "mixed profile");
    require(negotiate("opus", pause).starts_with("RTSP/1.0 415"), "unexpected MAT selection");
    std::cout << "PASS ANNOUNCE parsing, codec selection and confirmation\n";
    return 0;
  } catch (const std::exception &e) { std::cerr << e.what() << '\n'; return 1; }
}
