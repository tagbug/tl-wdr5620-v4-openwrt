CC := clang
LD := ld.lld
OBJCOPY := llvm-objcopy
OBJDUMP := mips64-linux-gnu-objdump
PYTHON := python3

MIPS_FLAGS := --target=mipsel-unknown-none-elf -march=mips32r2 -mabi=32 -EL \
	-G 0 -Os -ffreestanding -fno-pic -mno-abicalls -Wall -Wextra -Werror
LDFLAGS := -m elf32ltsmip -T bootstub.ld --gc-sections

COMMON_C := crc32.c lzma_dec.c uimage.c main.c
RAMBOOT_OBJS := start.ramboot.o crc32.ramboot.o lzma_dec.ramboot.o uimage.ramboot.o main.ramboot.o
CHAIN_OBJS := start.chain.o crc32.chain.o lzma_dec.chain.o uimage.chain.o main.chain.o

.PHONY: all clean test disasm

all: ramboot_stub.bin chainloader_raw.bin

%.ramboot.o: %.S
	$(CC) $(MIPS_FLAGS) -DMODE_RAMBOOT=1 -c $< -o $@

%.ramboot.o: %.c
	$(CC) $(MIPS_FLAGS) -DMODE_RAMBOOT=1 -ffunction-sections -fdata-sections -c $< -o $@

%.chain.o: %.S
	$(CC) $(MIPS_FLAGS) -DMODE_CHAINLOADER=1 -c $< -o $@

%.chain.o: %.c
	$(CC) $(MIPS_FLAGS) -DMODE_CHAINLOADER=1 -ffunction-sections -fdata-sections -c $< -o $@

ramboot_stub.elf: $(RAMBOOT_OBJS) bootstub.ld
	$(LD) $(LDFLAGS) $(RAMBOOT_OBJS) -o $@

chainloader_raw.elf: $(CHAIN_OBJS) bootstub.ld
	$(LD) $(LDFLAGS) $(CHAIN_OBJS) -o $@

ramboot_stub.bin: ramboot_stub.elf
	$(OBJCOPY) -O binary $< $@

chainloader_raw.bin: chainloader_raw.elf
	$(OBJCOPY) -O binary $< $@

test_lzma_vectors.h:
	$(PYTHON) -c '\
import lzma, struct; \
plain = b"Hello TL-WDR5620 v4! Test LZMA + CRC32 + uImage parser! " * 3; \
eos = lzma.compress(plain, format=lzma.FORMAT_ALONE, filters=[{"id": lzma.FILTER_LZMA1, "dict_size": 0x10000, "lc": 1, "lp": 2, "pb": 2}]); \
known = eos[:5] + struct.pack("<Q", len(plain)) + eos[13:]; \
arr = lambda n, b: "static const uint8_t " + n + "[] = {" + ",".join(f"0x{x:02x}" for x in b) + "};"; \
open("$@", "w").write(arr("vec_plain", plain) + "\n" + arr("vec_lzma_known", known) + "\n" + arr("vec_lzma_eos", eos) + "\n")'

test_host: test_bootstub.c crc32.c lzma_dec.c uimage.c test_lzma_vectors.h
	gcc -O2 -Wall -Wextra -Werror test_bootstub.c crc32.c lzma_dec.c uimage.c -o $@

test_mipsel: test_bootstub.c crc32.c lzma_dec.c uimage.c test_lzma_vectors.h
	$(CC) $(MIPS_FLAGS) -c test_bootstub.c -o test_bootstub.test.o
	$(CC) $(MIPS_FLAGS) -c crc32.c -o crc32.test.o
	$(CC) $(MIPS_FLAGS) -c lzma_dec.c -o lzma_dec.test.o
	$(CC) $(MIPS_FLAGS) -c uimage.c -o uimage.test.o
	$(LD) -m elf32ltsmip -static --image-base=0x00400000 -e _start test_bootstub.test.o crc32.test.o lzma_dec.test.o uimage.test.o -o $@

test: test_host test_mipsel
	./test_host
	qemu-mipsel-static ./test_mipsel

disasm: ramboot_stub.elf chainloader_raw.elf
	$(OBJDUMP) -h -d $< | head -n 120

clean:
	rm -f *.o *.elf *.bin test_host test_mipsel test_lzma_vectors.h
