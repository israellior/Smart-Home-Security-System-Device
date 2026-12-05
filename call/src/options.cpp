#include "options.h"

#include <charconv>
#include <cstdlib>
#include <functional>
#include <map>
#include <regex>

namespace porch::call {
namespace {

bool parse_int(const std::string& text, int& out) {
  const char* end = text.data() + text.size();
  auto [ptr, ec] = std::from_chars(text.data(), end, out);
  return ec == std::errc() && ptr == end;
}

bool matches(const std::string& text, const char* pattern) {
  return std::regex_match(text, std::regex(pattern));
}

// "continuous", "default" or a positive distance in metres.
bool valid_focus(const std::string& text) {
  if (text == "continuous" || text == "default") {
    return true;
  }
  char* end = nullptr;
  const double metres = std::strtod(text.c_str(), &end);
  return end != text.c_str() && *end == '\0' && metres > 0;
}

}  // namespace

std::string usage() {
  return R"(porchlight-call: the doorbell's side of a live view, through Amazon KVS.

  porchlight-call --channel NAME --region R --thing NAME \
      --credentials-endpoint HOST --role-alias NAME [options]

Modes
  (default)                join the storage session, stay until SIGTERM
  --check                  credentials and the channel only, then exit
  --dry-run                the pipelines only, no AWS; runs --dry-run-seconds

Where (from the server, in viewer-requested)
  --channel NAME  --region R  --thing NAME
  --credentials-endpoint HOST  --role-alias NAME
  --iot-dir DIR            this doorbell's key and certificate (/etc/porchlight/iot)
  --ca-file FILE           trusted roots (/etc/ssl/certs/ca-certificates.crt)
  --cache-file FILE        where the SDK keeps endpoints between calls

Picture
  --video camera|test      --size WxH (640x360)   --fps N (30)
  --bitrate-kbps N (1500)  --min-bitrate-kbps N (300)  --max-bitrate-kbps N (2500)
  --focus continuous|default|METRES               --clock (burn in the time)

Sound
  --audio alsa|test|none   --mic-device DEV
  --talkback alsa|null|off --speaker-device DEV   --aec on|off
  --opus-bitrate BPS (32000)

Staying up
  --reconnect-timeout S (60)  --dry-run-seconds S (10)  --log-level N (4)
  --status-fd N            tell porchlightd "live <session>" and "down", a line each

Exit codes: 0 stopped, 1 configuration (will fail the same way again), 2 media.
)";
}

ParseResult parse_options(const std::vector<std::string>& args) {
  Options o;
  ParseResult result;

  auto int_in = [](int& field, int lo, int hi) {
    return [&field, lo, hi](const std::string& v) {
      int n = 0;
      if (!parse_int(v, n) || n < lo || n > hi) {
        return std::string("expected a whole number from ") + std::to_string(lo) + " to " +
               std::to_string(hi) + ", got '" + v + "'";
      }
      field = n;
      return std::string();
    };
  };
  auto seconds_in = [](std::chrono::seconds& field, int lo, int hi) {
    return [&field, lo, hi](const std::string& v) {
      int n = 0;
      if (!parse_int(v, n) || n < lo || n > hi) {
        return std::string("expected seconds from ") + std::to_string(lo) + " to " +
               std::to_string(hi) + ", got '" + v + "'";
      }
      field = std::chrono::seconds(n);
      return std::string();
    };
  };
  auto text = [](std::string& field) {
    return [&field](const std::string& v) {
      field = v;
      return std::string();
    };
  };
  auto choice = [](auto& field, std::map<std::string, std::decay_t<decltype(field)>> names) {
    return [&field, names](const std::string& v) {
      auto it = names.find(v);
      if (it == names.end()) {
        std::string list;
        for (const auto& [name, value] : names) {
          list += (list.empty() ? "" : "|") + name;
        }
        return "expected " + list + ", got '" + v + "'";
      }
      field = it->second;
      return std::string();
    };
  };

  std::string size;
  std::string aec = "on";
  const std::map<std::string, std::function<std::string(const std::string&)>> valued = {
      {"--channel", text(o.channel)},
      {"--region", text(o.region)},
      {"--thing", text(o.thing)},
      {"--credentials-endpoint", text(o.credentials_endpoint)},
      {"--role-alias", text(o.role_alias)},
      {"--iot-dir", text(o.iot_dir)},
      {"--ca-file", text(o.ca_file)},
      {"--cache-file", text(o.cache_file)},
      {"--video", choice(o.video, {{"camera", VideoSource::Camera}, {"test", VideoSource::Test}})},
      {"--size", text(size)},
      {"--fps", int_in(o.fps, 1, 60)},
      {"--bitrate-kbps", int_in(o.bitrate_kbps, 100, 5000)},
      {"--min-bitrate-kbps", int_in(o.min_bitrate_kbps, 100, 5000)},
      {"--max-bitrate-kbps", int_in(o.max_bitrate_kbps, 100, 5000)},
      {"--focus", text(o.focus)},
      {"--audio", choice(o.audio, {{"alsa", AudioSource::Alsa}, {"test", AudioSource::Test},
                                   {"none", AudioSource::None}})},
      {"--mic-device", text(o.mic_device)},
      {"--talkback", choice(o.talkback, {{"alsa", Talkback::Alsa}, {"null", Talkback::Null},
                                         {"off", Talkback::Off}})},
      {"--speaker-device", text(o.speaker_device)},
      {"--aec", text(aec)},
      {"--opus-bitrate", int_in(o.opus_bitrate, 6000, 128000)},
      {"--reconnect-timeout", seconds_in(o.reconnect_timeout, 5, 3600)},
      {"--dry-run-seconds", seconds_in(o.dry_run_seconds, 1, 3600)},
      {"--log-level", int_in(o.log_level, 1, 7)},
      // 0-2 are the standard streams, which are not for this.
      {"--status-fd", int_in(o.status_fd, 3, 1023)},
  };

  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& a = args[i];
    if (a == "-h" || a == "--help") {
      result.help = true;
      return result;
    }
    if (a == "--check") {
      o.mode = Mode::Check;
      continue;
    }
    if (a == "--dry-run") {
      o.mode = Mode::DryRun;
      continue;
    }
    if (a == "--clock") {
      o.clock = true;
      continue;
    }
    auto it = valued.find(a);
    if (it == valued.end()) {
      result.error = "unknown argument '" + a + "'";
      return result;
    }
    if (i + 1 >= args.size()) {
      result.error = a + " needs a value";
      return result;
    }
    if (std::string err = it->second(args[++i]); !err.empty()) {
      result.error = a + ": " + err;
      return result;
    }
  }

  if (!size.empty()) {
    const auto x = size.find('x');
    if (x == std::string::npos || !parse_int(size.substr(0, x), o.width) ||
        !parse_int(size.substr(x + 1), o.height)) {
      result.error = "--size: expected WIDTHxHEIGHT, got '" + size + "'";
      return result;
    }
  }
  // 4:2:0 halves both dimensions for the colour planes, and x264 refuses an
  // odd one rather than guessing.
  if (o.width < 64 || o.height < 64 || o.width > 1920 || o.height > 1080 || o.width % 2 ||
      o.height % 2) {
    result.error = "--size: " + std::to_string(o.width) + "x" + std::to_string(o.height) +
                   " - both sides even, from 64x64 to 1920x1080";
    return result;
  }
  if (o.min_bitrate_kbps > o.bitrate_kbps || o.bitrate_kbps > o.max_bitrate_kbps) {
    result.error = "bitrates: need min <= start <= max, got " + std::to_string(o.min_bitrate_kbps) +
                   " <= " + std::to_string(o.bitrate_kbps) + " <= " +
                   std::to_string(o.max_bitrate_kbps);
    return result;
  }
  if (!valid_focus(o.focus)) {
    result.error = "--focus: expected continuous, default or a distance in metres, got '" +
                   o.focus + "'";
    return result;
  }
  if (aec != "on" && aec != "off") {
    result.error = "--aec: expected on|off, got '" + aec + "'";
    return result;
  }
  o.aec = aec == "on";

  if (o.mode != Mode::DryRun) {
    // Checked as patterns, not just for presence: they become parts of URLs
    // and of an IAM resource name, and a value with a slash or a space in it
    // fails far away with an error that does not name it.
    const std::pair<const char*, const std::string*> required[] = {
        {"--channel", &o.channel},
        {"--region", &o.region},
        {"--thing", &o.thing},
        {"--credentials-endpoint", &o.credentials_endpoint},
        {"--role-alias", &o.role_alias},
    };
    for (const auto& [name, value] : required) {
      if (value->empty()) {
        result.error = std::string(name) + " is required (it comes from the server)";
        return result;
      }
    }
    if (!matches(o.channel, "[A-Za-z0-9_.-]{1,256}")) {
      result.error = "--channel: '" + o.channel + "' is not a channel name";
      return result;
    }
    if (!matches(o.region, "[a-z]{2}(-[a-z]+)+-[0-9]")) {
      result.error = "--region: '" + o.region + "' is not a region";
      return result;
    }
    if (!matches(o.thing, "[A-Za-z0-9:_-]{1,128}")) {
      result.error = "--thing: '" + o.thing + "' is not a thing name";
      return result;
    }
    if (!matches(o.credentials_endpoint, "[A-Za-z0-9.-]{1,253}")) {
      result.error = "--credentials-endpoint: '" + o.credentials_endpoint + "' is not a host name";
      return result;
    }
    if (!matches(o.role_alias, "[A-Za-z0-9=,@._-]{1,128}")) {
      result.error = "--role-alias: '" + o.role_alias + "' is not a role alias";
      return result;
    }
  }

  result.options = o;
  return result;
}

}  // namespace porch::call
