// Test commands for the macOS build only; the iOS app does not contain them.
//
// The retail executable still has the developers' table of options (game.ini on their own machines,
// no such file on the disc), and the game's scripts still look options up in it by name. A line
// "console <NAME> <value>" in the input script (input_script.cpp) changes one, for example
// "console GOD_MODE 1", so that more of the game can be loaded and its shaders recorded.
// SPIDERMAN3_OPTIONS="NAME=value,NAME=value" does the same at launch.
//
// Addresses belong to default.xex 0.0.0.1 (title 415607E2, media 5E753988).

#include "spiderman3_pch.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <set>
#include <sstream>
#include <string>

namespace {

// 16 bytes per option: name, address of the value, type (1 yes/no, 2 whole number, 3 number, 4 text), 0.
constexpr uint32_t kOptions = 0x82C0E2F8;
std::atomic<uint8_t*> g_base{nullptr};
std::mutex g_command_mutex;
std::string g_command;  // for the game's thread
std::atomic<bool> g_has_command{false};

bool SetOption(uint8_t* base, const std::string& name, const std::string& value) {
  for (uint32_t entry = kOptions;; entry += 16) {
    const uint32_t text = REX_LOAD_U32(entry);
    const uint32_t type = REX_LOAD_U32(entry + 8);
    if (text < 0x82000000 || type == 0 || type > 4) {
      return false;
    }
    if (name != reinterpret_cast<const char*>(base + text)) {
      continue;
    }
    const uint32_t address = REX_LOAD_U32(entry + 4);
    if (type == 1) {
      REX_STORE_U8(address, std::atoi(value.c_str()) != 0);
    } else if (type == 2) {
      REX_STORE_U32(address, static_cast<uint32_t>(std::atoi(value.c_str())));
    } else if (type == 3) {
      const float number = std::strtof(value.c_str(), nullptr);
      uint32_t bits;
      std::memcpy(&bits, &number, 4);
      REX_STORE_U32(address, bits);
    } else {
      return false;
    }
    return true;
  }
}

}  // namespace

void RequestConsoleCommand(const std::string& command) {
  std::istringstream words(command);
  std::string name, value;
  words >> name >> value;
  if (name == "where" || name == "goto" || name == "move" || name == "complete" ||
      name == "missions" || name == "launch") {
    std::lock_guard lock(g_command_mutex);
    g_command = command;
    g_has_command.store(true);
    return;
  }
  uint8_t* base = g_base.load();
  const bool set = base && SetOption(base, name, value);
  std::fprintf(stderr, "test option %s = %s: %s\n", name.c_str(), value.c_str(), set ? "set" : "no such option");
}

namespace {

float LoadFloat(uint8_t* base, uint32_t address) {
  const uint32_t bits = REX_LOAD_U32(address);
  float value;
  std::memcpy(&value, &bits, 4);
  return value;
}

void StoreFloat(uint8_t* base, uint32_t address, float value) {
  uint32_t bits;
  std::memcpy(&bits, &value, 4);
  REX_STORE_U32(address, bits);
}

}  // namespace

REX_EXTERN(__imp__sub_82298440);  // set an entity's position, as the scripts do
REX_EXTERN(__imp__sub_823C6F08);  // end the running mission: manager, success, skip the rewards
REX_EXTERN(__imp__sub_823B8F90);  // choose a mission as the next one: manager, mission, manager + 404
REX_EXTERN(__imp__sub_823A9958);  // prepare the chosen mission: manager
REX_EXTERN(__imp__sub_825CEF40);  // fade the screen out
REX_EXTERN(__imp__sub_828B2660);  // a script calls one of the game's functions

namespace {

// All missions: a vector of pointers at manager + 588. A mission's description (pointer at +8) has
// its position at +0, its number (a float) at +28, two names at +36 and +40 and flags at +60.
constexpr uint32_t kMissionManager = 0x82D3A6B0;

const char* Text(uint8_t* base, uint32_t address) {
  return address < 0x10000 ? "" : reinterpret_cast<const char*>(base + address + (address >= 0xE0000000u ? 0x1000u : 0u));
}

void ListMissions(uint8_t* base) {
  const uint32_t list = REX_LOAD_U32(REX_LOAD_U32(kMissionManager) + 588);
  for (uint32_t at = REX_LOAD_U32(list + 4); at < REX_LOAD_U32(list + 8); at += 4) {
    const uint32_t info = REX_LOAD_U32(REX_LOAD_U32(at) + 8);
    std::fprintf(stderr, "mission %.0f at %.0f %.0f %.0f: %.40s / %.40s flags %08X\n", LoadFloat(base, info + 28),
                 LoadFloat(base, info), LoadFloat(base, info + 4), LoadFloat(base, info + 8),
                 Text(base, REX_LOAD_U32(info + 36)), Text(base, REX_LOAD_U32(info + 40)), REX_LOAD_U32(info + 60));
  }
}

// What the game does when the player punches a mission's icon (sub_823C76E0), for any mission.
void LaunchMission(const PPCContext& ctx, uint8_t* base, float number) {
  const uint32_t manager = REX_LOAD_U32(kMissionManager);
  const uint32_t list = REX_LOAD_U32(manager + 588);
  uint32_t mission = 0;
  for (uint32_t at = REX_LOAD_U32(list + 4); at < REX_LOAD_U32(list + 8) && !mission; at += 4) {
    const uint32_t info = REX_LOAD_U32(REX_LOAD_U32(at) + 8);
    if (LoadFloat(base, info + 28) == number) {
      mission = REX_LOAD_U32(at);
    }
  }
  if (!mission) {
    std::fprintf(stderr, "no mission %.0f\n", number);
    return;
  }
  PPCContext own = ctx;
  const auto call = [&](PPCFunc* function, uint32_t r3, uint32_t r4, uint32_t r5) {
    own.r1.u64 = ctx.r1.u32 - 1024;
    own.r3.u64 = r3;
    own.r4.u64 = r4;
    own.r5.u64 = r5;
    own.r6.u64 = 0;
    own.r7.u64 = 0;
    function(own, base);
  };
  call(__imp__sub_823C6F08, manager, 0, 1);
  call(__imp__sub_823B8F90, manager, mission, manager + 404);
  if (!(REX_LOAD_U32(REX_LOAD_U32(mission + 8) + 60) & 0x80000)) {
    call(__imp__sub_823A9958, manager, 0, 0);
  }
  REX_STORE_U32(manager + 468, REX_LOAD_U32(manager + 468) | 0x08000000);
  own.f1.f64 = LoadFloat(base, 0x82009540);
  call(__imp__sub_825CEF40, REX_LOAD_U32(0x82DD78B8 + 108), 0, 0);
  REX_STORE_U32(manager + 468, REX_LOAD_U32(manager + 468) | 17);
  std::fprintf(stderr, "launched mission %.0f\n", number);
}

}  // namespace

// "where" logs the hero's position and the mission manager's state and key position; "goto x y z"
// puts the hero there (y is up) and "move dx dy dz" moves by that much; "complete" ends the running mission as a success,
// "missions" lists all missions and "launch <number>" starts one. Runs on the game's thread,
// between two script calls, with a context of its own.
REX_HOOK_RAW(sub_828B2660) {
  if (g_has_command.load(std::memory_order_relaxed)) {
    std::string command;
    {
      std::lock_guard lock(g_command_mutex);
      command = g_command;
      g_has_command.store(false);
    }
    const uint32_t game = REX_LOAD_U32(0x82FB6368);
    const uint32_t hero = game ? REX_LOAD_U32(game + 532) : 0;
    const uint32_t handle = hero ? REX_LOAD_U32(hero + 4) : 0;
    const uint32_t slot = REX_LOAD_U32(0x82DDB504) + (handle << 3 & 0x1FFF8);
    const uint32_t entity = handle && REX_LOAD_U32(slot + 4) == handle ? REX_LOAD_U32(slot) : 0;
    if (entity) {
      const uint32_t place = REX_LOAD_U32(entity + 16) + 48;
      float at[3] = {LoadFloat(base, place), LoadFloat(base, place + 4), LoadFloat(base, place + 8)};
      std::istringstream words(command);
      std::string name;
      float given[3] = {};
      words >> name >> given[0] >> given[1] >> given[2];
      if (name == "missions") {
        ListMissions(base);
      } else if (name == "launch") {
        LaunchMission(ctx, base, given[0]);
      } else if (name == "complete") {
        PPCContext own = ctx;
        own.r1.u64 = ctx.r1.u32 - 1024;
        own.r3.u64 = REX_LOAD_U32(0x82D3A6B0);
        own.r4.u64 = 1;
        own.r5.u64 = 0;
        __imp__sub_823C6F08(own, base);
      } else if (name != "where") {
        PPCContext own = ctx;
        own.r1.u64 = ctx.r1.u32 - 1024;
        const uint32_t target = own.r1.u32 + 512;
        for (int i = 0; i < 3; ++i) {
          at[i] = name == "move" ? at[i] + given[i] : given[i];
          StoreFloat(base, target + 4 * i, at[i]);
        }
        REX_STORE_U32(target + 12, 0);
        own.r3.u64 = entity;
        own.r4.u64 = target;
        own.r5.u64 = 1;
        own.f1.f64 = 0;
        own.r7.u64 = 0;
        own.r8.u64 = 0;
        __imp__sub_82298440(own, base);
      }
      const uint32_t missions = REX_LOAD_U32(0x82D3A6B0);
      std::fprintf(stderr, "hero at %.1f %.1f %.1f; mission state %u id %u key %.1f %.1f %.1f\n", at[0],
                   at[1], at[2], REX_LOAD_U32(missions + 336), REX_LOAD_U32(missions + 352),
                   LoadFloat(base, missions + 364), LoadFloat(base, missions + 368),
                   LoadFloat(base, missions + 372));
      const uint32_t offered = REX_LOAD_U32(missions + 200);
      for (uint32_t i = 0; i < offered && i < 8 && name == "where"; ++i) {
        std::fprintf(stderr, "offered %u:", i);
        for (uint32_t at_word = missions + 8 + 24 * i; at_word < missions + 32 + 24 * i; at_word += 4) {
          std::fprintf(stderr, " %08X(%.1f)", REX_LOAD_U32(at_word), LoadFloat(base, at_word));
        }
        std::fprintf(stderr, "\n");
      }
    } else {
      std::fprintf(stderr, "no hero\n");
    }
  }
  __imp__sub_828B2660(ctx, base);
}

// Reads game.ini into the options, once at boot.
REX_EXTERN(__imp__sub_823A9BE0);
REX_HOOK_RAW(sub_823A9BE0) {
  __imp__sub_823A9BE0(ctx, base);
  g_base.store(base);
  if (const char* given = std::getenv("SPIDERMAN3_OPTIONS")) {
    std::istringstream list(given);
    for (std::string item; std::getline(list, item, ',');) {
      const size_t equals = item.find('=');
      if (equals != std::string::npos) {
        RequestConsoleCommand(item.substr(0, equals) + " " + item.substr(equals + 1));
      }
    }
  }
}

// Looks an option up by name. Says once which names the game asks for.
REX_EXTERN(__imp__sub_82387718);
REX_HOOK_RAW(sub_82387718) {
  static std::mutex mutex;
  static std::set<std::string> seen;
  if (ctx.r3.u32) {
    // Memory from 0xE0000000 up sits 4 KiB higher in the host's view.
    const uint32_t shift = ctx.r3.u32 >= 0xE0000000u ? 0x1000u : 0u;
    const std::string name = reinterpret_cast<const char*>(base + ctx.r3.u32 + shift);
    std::lock_guard lock(mutex);
    if (seen.insert(name).second) {
      std::fprintf(stderr, "option read: %s (lr %08X)\n", name.c_str(), static_cast<uint32_t>(ctx.lr));
    }
  }
  __imp__sub_82387718(ctx, base);
}

// Looks a text up by number. Logs the texts the scripts ask for (objectives, hints, dialogs), so a
// test script can see what the game wants without reading the picture.
REX_EXTERN(__imp__sub_8259E380);
REX_HOOK_RAW(sub_8259E380) {
  const uint32_t from = static_cast<uint32_t>(ctx.lr);
  __imp__sub_8259E380(ctx, base);
  if (from < 0x82290000 || from >= 0x822F0000 || ctx.r3.u32 < 0x10000) {
    return;
  }
  static std::mutex mutex;
  static std::string last;
  const uint32_t shift = ctx.r3.u32 >= 0xE0000000u ? 0x1000u : 0u;
  const std::string text = reinterpret_cast<const char*>(base + ctx.r3.u32 + shift);
  std::lock_guard lock(mutex);
  if (text != last) {
    last = text;
    std::fprintf(stderr, "text: %.160s\n", text.c_str());
  }
}
