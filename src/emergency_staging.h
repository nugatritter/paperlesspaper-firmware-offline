#pragma once

// The BLE upload is temporary. Keep the logical-to-physical block map only until commit.
template<uint32_t MaxBytes>
class EmergencyStaging {
   static constexpr uint32_t pageSize = 256;
   static constexpr uint32_t minBlockSize = 65536; // Smallest erase unit of the SerialFlash driver.
   static constexpr uint32_t programTimeoutMs = 500;
   static constexpr uint32_t eraseTimeoutMs = 2500;
   static constexpr uint32_t maxPages = (MaxBytes + pageSize - 1) / pageSize;
   uint32_t spareBlocks[(MaxBytes + minBlockSize - 1) / minBlockSize];
   uint8_t invertedPages[(maxPages + 7) / 8];
   struct Correction {
      uint32_t offset;
      uint8_t value;
   };
   Correction corrections[256];
   size_t correctionCount;
   uint32_t base, blockSize, nextSpare, sparesLeft, length, received, cursor;
   uint8_t page[pageSize];

   bool erase(uint32_t address) {
      if (!waitFlashIdle(programTimeoutMs)) return false;
      SerialFlash.eraseBlock(address);
      return waitFlashIdle(eraseTimeoutMs);
   }

   bool storePage(uint32_t offset, uint32_t count) {
      const uint32_t index = offset / blockSize, within = offset % blockSize;
      const uint32_t address = base + offset;
      if (!within && !erase(address)) return false;
      if (writeAndVerifyRangeRaw(address, page, count, programTimeoutMs)) return true;
      if (!waitFlashIdle(programTimeoutMs)) return false;

      // Some image bytes fail identically at different addresses. Give their backup a
      // different bit pattern. Each logical page can use its own verified backup.
      uint32_t &spare = spareBlocks[index];
      if (!spare && sparesLeft) {
         if (!erase(nextSpare)) return false;
         spare = nextSpare;
         nextSpare += blockSize;
         --sparesLeft;
      }
      alignas(4) uint8_t scratch[pageSize];
      if (spare) {
         for (uint32_t i = 0; i < count; ++i) scratch[i] = uint8_t(~page[i]);
         if (writeAndVerifyRangeRaw(spare + within, scratch, count, programTimeoutMs)) {
            const uint32_t number = offset / pageSize;
            invertedPages[number / 8] |= 1U << (number % 8);
            return true;
         }
         if (!waitFlashIdle(programTimeoutMs)) return false;
      }

      // Small slots or a second media fault can leave the primary as the only copy.
      // Keep just the bytes that differ. The image digest verifies the merged readback.
      SerialFlash.read(address, scratch, count);
      for (uint32_t i = 0; i < count; ++i) {
         if (scratch[i] == page[i]) continue;
         if (correctionCount == sizeof(corrections) / sizeof(corrections[0])) {
            Serial.printf("[EMERGENCY] Staging byte corrections exhausted at image offset %u.\n", offset + i);
            return false;
         }
         corrections[correctionCount++] = {offset + i, page[i]};
      }
      return true;
   }

public:
   bool begin(SerialFlashFile &slot, uint32_t bytes) {
      blockSize = SerialFlash.blockSize();
      base = slot.getFlashAddress();
      if (!slot || !bytes || bytes > MaxBytes || blockSize < minBlockSize ||
          blockSize % pageSize || base % blockSize || slot.size() > UINT32_MAX - base) return false;
      const uint32_t required = 1 + (bytes - 1) / blockSize;
      if (required > slot.size() / blockSize) return false;
      nextSpare = base + required * blockSize;
      sparesLeft = slot.size() / blockSize - required;
      memset(invertedPages, 0, sizeof(invertedPages));
      memset(spareBlocks, 0, sizeof(spareBlocks));
      correctionCount = 0;
      length = bytes;
      received = cursor = 0;
      return true;
   }

   uint32_t written() const { return received; }
   uint32_t size() const { return length; }
   void seek(uint32_t position) { cursor = position; }

   bool append(const uint8_t *data, uint32_t count) {
      if (count > length - received) return false;
      prepareSpiBusForFlash();
      while (count) {
         const uint32_t offset = received % pageSize;
         const uint32_t part = std::min(count, pageSize - offset);
         memcpy(page + offset, data, part);
         if ((offset + part == pageSize || received + part == length) &&
             !storePage(received - offset, offset + part)) return false;
         received += part;
         data += part;
         count -= part;
      }
      return true;
   }

   uint32_t read(void *buffer, uint32_t count) {
      if (received != length || cursor >= length) return 0;
      count = std::min(count, length - cursor);
      uint8_t *out = static_cast<uint8_t *>(buffer);
      uint32_t copied = 0;
      while (copied < count) {
         const uint32_t number = cursor / pageSize;
         const uint32_t part = std::min(count - copied, pageSize - cursor % pageSize);
         const bool inverted = (invertedPages[number / 8] & (1U << (number % 8))) != 0;
         const uint32_t address = inverted ? spareBlocks[cursor / blockSize] + cursor % blockSize : base + cursor;
         SerialFlash.read(address, out + copied, part);
         if (inverted) {
            for (uint32_t i = 0; i < part; ++i) out[copied + i] ^= 0xff;
         }
         cursor += part;
         copied += part;
      }
      const uint32_t start = cursor - count;
      auto entry = std::lower_bound(corrections, corrections + correctionCount, start,
            [](const Correction &item, uint32_t position) { return item.offset < position; });
      for (; entry != corrections + correctionCount && entry->offset < cursor; ++entry)
         out[entry->offset - start] = entry->value;
      return count;
   }
};
