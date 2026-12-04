#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

constexpr uint32_t base = 0x680000, blockBytes = 65536, imageBytes = 960118;
constexpr uint32_t primaryBytes = 15 * blockBytes;
struct SerialFlashFile {
   uint32_t capacity;
   explicit operator bool() const { return true; }
   uint32_t getFlashAddress() const { return base; }
   uint32_t size() const { return capacity; }
};

// Reconstruct logical offsets for pages that the previous firmware placed in a spare block.
struct Fault { uint32_t offset; uint8_t expected, observed; };
constexpr Fault reported[] = {
   {189952+0x47,0x32,0x30}, {195840+0xce,0x52,0x00}, {219392+0xb6,0x25,0x20},
   {249856+0x67,0x25,0x10}, {251904+0x47,0x50,0x08}, {386048+0x6a,0x36,0x31},
   {0x65543,0x26,0x21}, {456192+0xe3,0x12,0x11}, {456448+0x0e,0x02,0x00},
   {518912+0xac,0x06,0x10}, {928512+0x8d,0x03,0x00}
};
enum class Faults { None, Reported, AllPrimary, BothCopies };
struct {
   std::vector<uint8_t> bytes;
   Faults faults;
   unsigned programs, erases, mismatches;
   uint32_t blockSize() const { return blockBytes; }
   void eraseBlock(uint32_t address) {
      assert(address >= base && address % blockBytes == 0 && address <= base + bytes.size() - blockBytes);
      ++erases;
      std::fill_n(bytes.begin() + (address - base), blockBytes, 0xff);
   }
   void read(uint32_t address, void *out, uint32_t count) {
      assert(address >= base && address + count <= base + bytes.size());
      memcpy(out, bytes.data() + (address - base), count);
   }
} SerialFlash;

struct {
   template<typename... Args> void printf(const char *format, Args... args) { std::printf(format, args...); }
} Serial;
bool waitFlashIdle(uint32_t timeoutMs) { assert(timeoutMs <= 2500); return true; }
void prepareSpiBusForFlash() {}

bool writeAndVerifyRangeRaw(uint32_t address, const uint8_t *input, uint32_t count, uint32_t timeoutMs) {
   assert(timeoutMs <= 500 && count > 0 && count <= 256 && address % 256 == 0);
   assert(address >= base && address + count <= base + SerialFlash.bytes.size());
   ++SerialFlash.programs;
   const uint32_t relative = address - base;
   auto *output = SerialFlash.bytes.data() + relative;
   for (uint32_t i = 0; i < count; ++i) output[i] &= input[i];
   if (SerialFlash.faults == Faults::Reported) {
      for (const auto &fault : reported) {
         // A backup is at the same offset within its erase block. The bad pattern follows the data.
         if ((relative < primaryBytes && relative / 256 != fault.offset / 256) ||
             relative % blockBytes / 256 != fault.offset % blockBytes / 256) continue;
         const uint32_t i = fault.offset % 256;
         if (i < count && input[i] == fault.expected) output[i] = fault.observed;
      }
   } else if (SerialFlash.faults == Faults::BothCopies ||
              (SerialFlash.faults == Faults::AllPrimary && relative < primaryBytes)) {
      output[count-1] ^= 1;
   }
   const bool ok = memcmp(output, input, count) == 0;
   if (!ok) ++SerialFlash.mismatches;
   return ok;
}
#include "../src/emergency_staging.h"

int main() {
   std::vector<uint8_t> expected(imageBytes), actual(imageBytes);
   for (uint32_t i = 0; i < imageBytes; ++i) expected[i] = 1 + (i * 13 + i / 256) % 255;
   for (const auto &fault : reported) expected[fault.offset] = fault.expected;

   EmergencyStaging<imageBytes> staging{};
   for (auto fault : {Faults::None, Faults::Reported, Faults::AllPrimary, Faults::BothCopies}) {
      for (uint32_t capacity : {primaryBytes, 2 * primaryBytes}) {
         SerialFlashFile slot{capacity};
         SerialFlash.bytes.assign(capacity, 0);
         SerialFlash.faults = fault;
         SerialFlash.mismatches = 0;
         assert(staging.begin(slot, imageBytes));
         uint32_t offset = 0, packet = 0;
         while (offset < imageBytes) {
            SerialFlash.programs = SerialFlash.erases = 0;
            uint32_t count = std::min(imageBytes - offset, ++packet % 2 ? 507u : 8192u);
            const bool stored = staging.append(expected.data() + offset, count);
            // Bound flash work per ATT write. Recovery never copies previously accepted pages.
            assert(SerialFlash.erases <= 4 && SerialFlash.programs <= 2 * ((count + 255) / 256 + 1));
            if (!stored) break;
            offset += count;
         }
         if (fault == Faults::BothCopies || (fault == Faults::AllPrimary && capacity == primaryBytes)) {
            assert(offset < imageBytes && staging.read(actual.data(), 1) == 0);
            continue;
         }
         if (fault == Faults::Reported) assert(SerialFlash.mismatches == sizeof(reported)/sizeof(reported[0]));
         if (fault == Faults::AllPrimary) assert(SerialFlash.mismatches == (imageBytes + 255) / 256);
         assert(offset == imageBytes && staging.written() == imageBytes);
         assert(!staging.append(expected.data(), 1));
         assert(staging.read(actual.data(), imageBytes) == imageBytes && actual == expected);
         assert(staging.read(actual.data(), 1) == 0);
         for (const auto &entry : reported) {
            staging.seek(entry.offset - 5);
            assert(staging.read(actual.data(), 517) == 517);
            assert(memcmp(expected.data() + (entry.offset - 5), actual.data(), 517) == 0);
         }
      }
   }
   puts("PASS all recorded corruptions, every primary page failed, small slots, random seeks, exhausted storage");
}
