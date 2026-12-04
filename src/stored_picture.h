#pragma once

#include <stdint.h>
#include <string.h>

constexpr uint8_t storedPictureMagic[8] = {'E', 'Y', 'B', 'I', 'N', 'V', 1, 0xA5};
constexpr uint32_t storedPictureHeaderSize = 512;
constexpr uint32_t storedPicturePageSize = 256;

// Both formats precede the complete logical file (raw raster or BMP with its original header).
// Version 1 has one inversion bit per page. Version 2 inverts all primary pages and
// describes verified replacement pages allocated backwards from the end of the slot.
struct StoredPictureHeader {
   uint8_t bytes[storedPictureHeaderSize];
   static constexpr uint32_t bitmapOffset = 16;
   static constexpr uint32_t maxLength = (storedPictureHeaderSize - bitmapOffset) * 8 * storedPicturePageSize;
   static constexpr uint32_t spareEntries = (storedPictureHeaderSize - bitmapOffset) / 2;
   static constexpr uint16_t unusedSpare = 0xffff;

   void initialize(uint32_t length) {
      memset(bytes, 0, sizeof(bytes));
      memcpy(bytes, storedPictureMagic, sizeof(storedPictureMagic));
      setLength(length);
   }

   void initializeSpareFormat(uint32_t length) {
      initialize(length);
      bytes[6] = 2;
      memset(bytes + bitmapOffset, 0xff, sizeof(bytes) - bitmapOffset);
   }

   bool hasKnownMagic() const {
      return !memcmp(bytes, storedPictureMagic, 6) && (bytes[6] == 1 || bytes[6] == 2) &&
             bytes[7] == storedPictureMagic[7];
   }

   bool usesSpares() const { return bytes[6] == 2; }

   bool setSparePage(uint32_t ordinal, uint32_t page, bool inverted) {
      if (ordinal >= spareEntries || page >= maxLength / storedPicturePageSize) return false;
      const uint16_t entry = uint16_t(page | (inverted ? 0x8000 : 0));
      bytes[bitmapOffset + 2 * ordinal] = uint8_t(entry);
      bytes[bitmapOffset + 2 * ordinal + 1] = uint8_t(entry >> 8);
      return true;
   }

   uint16_t spareEntry(uint32_t ordinal) const {
      const uint8_t *entry = bytes + bitmapOffset + ordinal * 2;
      return uint16_t(entry[0]) | (uint16_t(entry[1]) << 8);
   }

   static uint32_t sparePosition(uint32_t physicalSize, uint32_t ordinal) {
      return (physicalSize / storedPicturePageSize - 1 - ordinal) * storedPicturePageSize;
   }

   void setLength(uint32_t length) { putWord(8, length); }
   uint32_t length() const { return word(8); }
   void setPageInverted(uint32_t page) { bytes[bitmapOffset + page / 8] |= uint8_t(1u << (page % 8)); }
   bool isPageInverted(uint32_t page) const { return (bytes[bitmapOffset + page / 8] & (1u << (page % 8))) != 0; }
   void seal() { putWord(12, checksum()); }

   bool valid(uint32_t physicalSize) const {
      if (!hasKnownMagic() || physicalSize < sizeof(bytes) || !length() || length() > maxLength ||
          length() > physicalSize - sizeof(bytes) || word(12) != checksum()) return false;
      if (!usesSpares()) return true;
      const uint32_t pages = (length() + storedPicturePageSize - 1) / storedPicturePageSize;
      const uint32_t slotPages = physicalSize / storedPicturePageSize;
      const uint32_t primaryEnd = sizeof(bytes) / storedPicturePageSize + pages;
      for (uint32_t ordinal = 0; ordinal < spareEntries; ++ordinal) {
         const uint16_t entry = spareEntry(ordinal);
         if (entry == unusedSpare) continue;
         const uint32_t page = entry & 0x7fff;
         if (page >= pages || slotPages < primaryEnd + ordinal + 1) return false;
         for (uint32_t prior = 0; prior < ordinal; ++prior)
            if ((spareEntry(prior) & 0x7fff) == page) return false;
      }
      return true;
   }

private:
   void putWord(uint32_t offset, uint32_t value) {
      for (uint32_t i = 0; i < 4; ++i) bytes[offset + i] = uint8_t(value >> (8 * i));
   }

   uint32_t word(uint32_t offset) const {
      uint32_t value = 0;
      for (uint32_t i = 0; i < 4; ++i) value |= uint32_t(bytes[offset + i]) << (8 * i);
      return value;
   }

   uint32_t checksum() const {
      uint32_t crc = UINT32_MAX;
      for (uint32_t i = 0; i < sizeof(bytes); ++i) {
         if (i >= 12 && i < bitmapOffset) continue;
         crc ^= bytes[i];
         for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0u);
      }
      return ~crc;
   }
};

template <typename FlashFile>
class StoredPictureReader {
   FlashFile physical;
   StoredPictureHeader header;
   uint32_t length = 0;
   uint32_t cursor = 0;
   bool encoded = false;
   // Cache contiguous primary runs, so reading an image with sparse replacements
   // only traverses the directory when crossing a replacement or seeking past it.
   uint32_t runStart = 0, runEnd = 0, physicalStart = 0;
   bool runInverted = true;

   void locateRun() {
      runStart = 0;
      runEnd = length;
      runInverted = true;
      const uint32_t page = cursor / storedPicturePageSize;
      for (uint32_t ordinal = 0; ordinal < header.spareEntries; ++ordinal) {
         const uint16_t entry = header.spareEntry(ordinal);
         if (entry == header.unusedSpare) continue;
         const uint32_t replacement = entry & 0x7fff;
         const uint32_t start = replacement * storedPicturePageSize;
         if (replacement == page) {
            runStart = start;
            runEnd = start + storedPicturePageSize;
            physicalStart = header.sparePosition(physical.size(), ordinal);
            runInverted = (entry & 0x8000) != 0;
            return;
         }
         if (replacement > page && start < runEnd) runEnd = start;
         if (replacement < page && start + storedPicturePageSize > runStart) runStart = start + storedPicturePageSize;
      }
      physicalStart = storedPictureHeaderSize + runStart;
   }

   uint32_t readWithSpares(uint8_t *output, uint32_t count) {
      uint32_t copied = 0;
      alignas(4) uint8_t wire[storedPicturePageSize];
      while (copied < count) {
         if (cursor < runStart || cursor >= runEnd) locateRun();
         uint32_t span = runEnd - cursor;
         if (span > count - copied) span = count - copied;
         const uint32_t pageRemaining = storedPicturePageSize - cursor % storedPicturePageSize;
         if (span > pageRemaining) span = pageRemaining;
         physical.seek(physicalStart + (cursor - runStart));
         // SerialFlash transfers this buffer in both directions. Use the same
         // dummy bytes as write verification, including for unaligned row reads.
         memset(wire, 0xff, sizeof(wire));
         const uint32_t received = physical.read(wire, span);
         if (runInverted) {
            for (uint32_t i = 0; i < received; ++i) output[copied + i] = uint8_t(~wire[i]);
         } else {
            memcpy(output + copied, wire, received);
         }
         copied += received;
         cursor += received;
         if (received != span) break;
      }
      return copied;
   }

public:
   explicit StoredPictureReader(FlashFile file) : physical(file) {
      if (!physical) return;
      physical.seek(0);
      memset(header.bytes, 0xff, sizeof(header.bytes));
      if (physical.read(header.bytes, sizeof(storedPictureMagic)) != sizeof(storedPictureMagic)) return;
      if (header.hasKnownMagic()) {
         const uint32_t rest = sizeof(header.bytes) - sizeof(storedPictureMagic);
         if (physical.read(header.bytes + sizeof(storedPictureMagic), rest) != rest || !header.valid(physical.size())) return;
         encoded = true;
         length = header.length();
      } else {
         // Neither half of this signature can occur in an indexed native raster or BMP prefix.
         // Recognize a damaged signature before treating the slot as a legacy raster.
         if (!memcmp(header.bytes, storedPictureMagic, 4) ||
             (!memcmp(header.bytes + 4, storedPictureMagic + 4, 2) &&
              (header.bytes[6] == 1 || header.bytes[6] == 2) && header.bytes[7] == storedPictureMagic[7])) return;
         length = physical.size();
         physical.seek(0);
      }
   }

   explicit operator bool() const { return length != 0; }
   bool isEncoded() const { return encoded; }
   uint32_t size() const { return length; }
   void seek(uint32_t offset) {
      cursor = offset < length ? offset : length;
      if (!encoded || !header.usesSpares()) physical.seek(cursor + (encoded ? storedPictureHeaderSize : 0));
   }

   uint32_t read(void *buffer, uint32_t count) {
      if (cursor >= length || !count) return 0;
      if (count > length - cursor) count = length - cursor;
      auto output = static_cast<uint8_t *>(buffer);
      if (encoded && header.usesSpares()) return readWithSpares(output, count);
      const uint32_t received = physical.read(output, count);
      if (encoded) {
         for (uint32_t copied = 0; copied < received;) {
            const uint32_t offset = cursor + copied;
            uint32_t span = storedPicturePageSize - offset % storedPicturePageSize;
            if (span > received - copied) span = received - copied;
            if (header.isPageInverted(offset / storedPicturePageSize))
               for (uint32_t i = 0; i < span; ++i) output[copied + i] ^= 0xff;
            copied += span;
         }
      }
      cursor += received;
      return received;
   }

   void close() {
      physical.close();
      length = cursor = 0;
      encoded = false;
   }
};

class SerialFlashFile;
using StoredPictureFile = StoredPictureReader<SerialFlashFile>;
