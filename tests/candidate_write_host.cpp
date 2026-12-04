#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

#include "../src/stored_picture.h"

constexpr uint32_t slotAddress = 0x10000, slotSize = 983040, imageLength = 960118;
constexpr uint32_t pageSize = storedPicturePageSize, prefix = storedPictureHeaderSize;

struct Fault {
   uint32_t offset;
   uint8_t expected, observed;
};

// Primary staging offsets relative to 0x680000, recorded between 09:30:00 and 09:31:40.
const std::vector<Fault> optimizedFaults{
   {0x17116,0x30,0x20}, {0x17315,0x60,0x40}, {0x1c787,0x23,0x10}, {0x71c65,0x25,0x21},
   {0x72117,0x50,0x10}, {0x7a393,0x00,0x10}, {0x7b3c9,0x60,0x10}, {0x869a1,0x25,0x21},
   {0x8ad2e,0x22,0x10}, {0x8ef23,0x25,0x10}, {0xa313f,0x55,0x51}, {0xa668c,0x22,0x10},
   {0xaccca,0x20,0x10}, {0xb15ad,0x62,0x10}, {0xb38aa,0x02,0x10}, {0xc0052,0x52,0x10},
   {0xc3bde,0x05,0x01}, {0xcf0dc,0x25,0x10}, {0xd3b5e,0x60,0x10}, {0xd44b6,0x50,0x51},
   {0xdefe8,0x52,0x10}, {0xdf96e,0x25,0x21}, {0xe1000,0x20,0x00}
};
const std::vector<Fault> originalFaults{
   {0x07ba5,0x03,0x02}, {0x497d2,0x36,0x31}, {0x6bd54,0x06,0x10}, {0x719dd,0x35,0x34},
   {0x851db,0x26,0x21}, {0x86dfe,0x51,0x00}, {0xacfdf,0x50,0x10}, {0xad60f,0x25,0x00},
   {0xb4e6e,0x25,0x21}, {0xb6f22,0x32,0x10}, {0xb9e0f,0x23,0x21}, {0xbc0b0,0x50,0x10},
   {0xbcf4f,0x50,0x10}
};

struct MockFlash {
   std::vector<uint8_t> bytes;
   std::vector<Fault> faults;
   std::vector<uint32_t> badPages;
   uint32_t badFrom = UINT32_MAX;
   unsigned mismatches = 0;

   void erase(uint32_t capacity = slotSize) {
      bytes.assign(capacity, 0xff);
      faults.clear();
      badPages.clear();
      badFrom = UINT32_MAX;
      mismatches = 0;
   }

   void write(uint32_t address, const void *input, uint32_t length) {
      assert(address >= slotAddress);
      const uint32_t offset = address - slotAddress;
      assert(offset <= bytes.size() && length <= bytes.size() - offset);
      assert(length > 0 && length <= pageSize - offset % pageSize);
      const auto data = static_cast<const uint8_t *>(input);
      const bool badPage = offset >= badFrom ||
            std::find(badPages.begin(), badPages.end(), offset / pageSize) != badPages.end();
      auto fault = std::lower_bound(faults.begin(), faults.end(), offset,
            [](const Fault &entry, uint32_t position) { return entry.offset < position; });
      for (uint32_t i = 0; i < length; ++i) {
         uint8_t programmed = data[i];
         if (fault != faults.end() && fault->offset == offset + i) {
            if (programmed == fault->expected) programmed = fault->observed;
            ++fault;
         }
         if (badPage) programmed ^= 1;
         bytes[offset + i] &= programmed; // An unerased NOR bit cannot be set by programming.
      }
   }

   void read(uint32_t address, void *output, uint32_t length) const {
      assert(address >= slotAddress);
      const uint32_t offset = address - slotAddress;
      assert(offset <= bytes.size() && length <= bytes.size() - offset);
      std::memcpy(output, bytes.data() + offset, length);
   }
} SerialFlash;

class SerialFlashFile {
   uint32_t cursor = 0;
public:
   explicit operator bool() const { return true; }
   uint32_t size() const { return SerialFlash.bytes.size(); }
   uint32_t getFlashAddress() const { return slotAddress; }
   void seek(uint32_t offset) { cursor = offset; }
   uint32_t position() const { return cursor; }
   uint32_t available() const { return cursor < size() ? size() - cursor : 0; }
   uint32_t read(void *buffer, uint32_t length) {
      length = std::min(length, available());
      SerialFlash.read(slotAddress + cursor, buffer, length);
      cursor += length;
      return length;
   }
   void close() {}
};

static bool waitFlashIdle() { return true; }

static bool writeAndVerifyRangeRaw(uint32_t address, const uint8_t *input, uint32_t length) {
   uint8_t check[pageSize];
   while (length) {
      const auto part = std::min(pageSize - address % pageSize, length);
      bool verified = false;
      for (int attempt = 0; attempt < 3 && !verified; ++attempt) {
         SerialFlash.write(address, input, part);
         SerialFlash.read(address, check, part);
         verified = std::equal(check, check + part, input);
      }
      if (!verified) { ++SerialFlash.mismatches; return false; }
      address += part;
      input += part;
      length -= part;
   }
   return true;
}
#include "../src/candidate_write.h"

static bool writeImage(CandidatePageWriter &writer, SerialFlashFile &file, const std::vector<uint8_t> &image,
                       bool retry, uint32_t stride) {
   file.seek(0);
   for (uint32_t pos = 0; pos < image.size();) {
      const uint32_t part = std::min(stride, uint32_t(image.size() - pos));
      if (!writer.write(file, image.data() + pos, part, retry)) return false;
      pos += part;
   }
   SerialFlashFile reopened;
   return !retry || writer.writeHeader(reopened, image.size());
}

static void verifyReopened(const std::vector<uint8_t> &expected, bool encoded) {
   StoredPictureFile reader{SerialFlashFile{}};
   assert(reader && reader.isEncoded() == encoded);
   assert(reader.size() == (encoded ? expected.size() : SerialFlash.bytes.size()));
   std::vector<uint8_t> result(expected.size());
   assert(reader.read(result.data(), result.size()) == result.size());
   assert(result == expected);
   const auto length = uint32_t(expected.size());
   // Jump across primary/spare boundaries in both directions, including header, rows and EOF.
   for (uint32_t start : {length - 1, 0x17300u - 3, 118u, 254u, 0x17400u - 4, 0u, length - 601}) {
      reader.seek(start);
      const uint32_t count = std::min(600u, length - start);
      assert(reader.read(result.data(), count) == count);
      assert(std::equal(result.begin(), result.begin() + count, expected.begin() + start));
   }
   if (encoded) {
      reader.seek(length);
      assert(reader.read(result.data(), 1) == 0);
   }
}

static void checkRecovery(const std::vector<uint8_t> &image, const std::vector<Fault> &faults, uint32_t stride) {
   SerialFlashFile file;
   CandidatePageWriter writer(image.size());
   SerialFlash.erase();
   SerialFlash.faults = faults;
   assert(writeImage(writer, file, image, false, stride));
   uint32_t pages = 0, lastPage = UINT32_MAX;
   for (const auto &fault : faults) {
      assert(image[fault.offset] == fault.expected && SerialFlash.bytes[fault.offset] == fault.observed);
      if (fault.offset / pageSize != lastPage) ++pages;
      lastPage = fault.offset / pageSize;
   }
   assert(writer.faultPages() == pages);
   if (!pages) verifyReopened(image, false);

   SerialFlash.erase();
   // This byte was good in the first candidate pass. A plain 0x60 here failed only in
   // the encoded retry, after the prefix moved the BMP to 0x10200 (physical 0x27515).
   SerialFlash.faults = {{prefix + 0x17315,0x60,0x61}};
   assert(writeImage(writer, file, image, true, stride));
   assert(SerialFlash.bytes[prefix + 0x17315] == uint8_t(~image[0x17315]));
   verifyReopened(image, true);
}

static void checkSpares(const std::vector<uint8_t> &image) {
   SerialFlashFile file;
   const uint32_t lastPage = uint32_t(image.size()-1) / pageSize;
   CandidatePageWriter writer(image.size());
   SerialFlash.erase();
   // New errors in complemented payload, crossing slice boundaries and including a short
   // final page. The first tail spare also fails, leaving a hole in the persisted map.
   SerialFlash.badPages = {prefix / pageSize, prefix / pageSize + 0x173, prefix / pageSize + lastPage,
                           slotSize / pageSize - 1};
   assert(writeImage(writer, file, image, true, 600));
   assert(SerialFlash.mismatches == 4 && writer.sparePagesUsed() == 3);
   StoredPictureHeader directory;
   SerialFlash.read(slotAddress, directory.bytes, sizeof(directory.bytes));
   assert(directory.spareEntry(0) == directory.unusedSpare);
   assert(directory.spareEntry(1) == 0x8000);
   assert(directory.spareEntry(2) == 0x173);
   assert(directory.spareEntry(3) == lastPage);
   verifyReopened(image, true);
   SerialFlash.bytes[16] ^= 1;
   assert(!StoredPictureFile(SerialFlashFile{}));

   for (const uint32_t capacity : {slotSize, prefix + (lastPage + 1) * pageSize}) {
      CandidatePageWriter broken(image.size());
      SerialFlash.erase(capacity);
      SerialFlash.badPages = {prefix / pageSize + lastPage};
      SerialFlash.badFrom = prefix + (lastPage + 1) * pageSize;
      assert(!writeImage(broken, file, image, true, 600));
      assert(std::all_of(SerialFlash.bytes.begin(), SerialFlash.bytes.begin() + prefix,
                         [](uint8_t value) { return value == 0xff; }));
   }
}

static std::vector<uint8_t> loadImage(const char *path) {
   std::ifstream bmp(path, std::ios::binary);
   assert(bmp);
   std::vector<uint8_t> image{std::istreambuf_iterator<char>(bmp), std::istreambuf_iterator<char>()};
   assert(image.size() == imageLength && image[0] == 'B' && image[1] == 'M');
   return image;
}

static void checkOptimized(const std::vector<uint8_t> &image) {
   for (const auto &fault : optimizedFaults) assert(image[fault.offset] == fault.expected);
   // The log gives a count but no addresses for the 18 first-pass candidate faults.
   // Model a subset which, as observed, excludes 0x17315.
   auto firstPass = optimizedFaults;
   firstPass.erase(firstPass.begin() + 1);
   firstPass.resize(18);
   checkRecovery(image, firstPass, 2048);
   checkSpares(image);
}

int main(int argc, char **argv) {
   std::vector<uint8_t> image(imageLength);
   for (uint32_t i = 0; i < image.size(); ++i) image[i] = uint8_t((i / 19u + i / 256u) % 103u);
   for (const auto &fault : optimizedFaults) image[fault.offset] = fault.expected;
   checkRecovery(image, {}, 2048);
   std::vector<Fault> faults;
   auto inject = [&](uint32_t offset) {
      faults.push_back({offset, image[offset], uint8_t(image[offset] ^ 0x37)});
   };
   for (uint32_t page = 0; page < 768; page += 2) {
      inject(page * pageSize);
      inject(page * pageSize + pageSize - 1);
   }
   inject(imageLength - 1);
   for (uint32_t stride : {2048u, 600u}) checkRecovery(image, faults, stride);
   checkOptimized(image);
   if (argc == 3 && !strcmp(argv[1], "--optimized")) checkOptimized(loadImage(argv[2]));
   else if (argc == 2) checkRecovery(loadImage(argv[1]), originalFaults, 2048);
   else assert(argc == 1);
   puts("PASS native BMP, split rows, previously unreported faults, persistent spare remap and exhausted storage");
}
