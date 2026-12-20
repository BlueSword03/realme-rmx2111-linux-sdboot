#!/usr/bin/env python3
"""Minimal ARM64 /dev/kvm EL2 hardware virtualization self-test for RMX2111.

Allocates a 64 KiB guest RAM page, executes four AArch64 instructions in EL1
under KVM EL2 (mov x0,#0x42; mov x1,#0x1337; add x2,x0,x1; str x2,[x3]),
and verifies the resulting KVM_EXIT_MMIO write carries 0x1379.
"""
import ctypes
import fcntl
import mmap
import os
import struct
import sys

KVM_GET_API_VERSION = 0xAE00
KVM_CREATE_VM = 0xAE01
KVM_CHECK_EXTENSION = 0xAE03
KVM_GET_VCPU_MMAP_SIZE = 0xAE04
KVM_CREATE_VCPU = 0xAE41
KVM_SET_USER_MEMORY_REGION = 0x4020AE46
KVM_RUN = 0xAE80
KVM_SET_ONE_REG = 0x4010AEAC
KVM_ARM_VCPU_INIT = 0x4020AEAE
KVM_ARM_PREFERRED_TARGET = 0x8020AEAF

KVM_EXIT_MMIO = 6
BASE_CORE = 0x6030000000100000
REG_X3 = BASE_CORE + 6
REG_PC = BASE_CORE + 64


def main():
    kvm = os.open("/dev/kvm", os.O_RDWR)
    api = fcntl.ioctl(kvm, KVM_GET_API_VERSION, 0)
    vcpu_mmap_sz = fcntl.ioctl(kvm, KVM_GET_VCPU_MMAP_SIZE, 0)
    max_vcpus = fcntl.ioctl(kvm, KVM_CHECK_EXTENSION, 9)
    print(f"/dev/kvm: API={api}, vcpu_mmap_size={vcpu_mmap_sz}, cap_nr_vcpus={max_vcpus}")

    vm = fcntl.ioctl(kvm, KVM_CREATE_VM, 0)
    vcpu = fcntl.ioctl(vm, KVM_CREATE_VCPU, 0)

    init = bytearray(32)
    fcntl.ioctl(vm, KVM_ARM_PREFERRED_TARGET, init)
    fcntl.ioctl(vcpu, KVM_ARM_VCPU_INIT, init)

    mem = mmap.mmap(-1, 65536, mmap.MAP_PRIVATE | mmap.MAP_ANONYMOUS, mmap.PROT_READ | mmap.PROT_WRITE)
    mem_addr = ctypes.addressof(ctypes.c_char.from_buffer(mem))
    code = struct.pack("<IIII", 0xD2800840, 0xD28266E1, 0x8B010002, 0xF9000062)
    mem[0 : len(code)] = code

    region = struct.pack("<IIQQQ", 0, 0, 0x40000000, 65536, mem_addr)
    fcntl.ioctl(vm, KVM_SET_USER_MEMORY_REGION, region)

    def set_reg(reg_id, val):
        v = ctypes.c_uint64(val)
        fcntl.ioctl(vcpu, KVM_SET_ONE_REG, struct.pack("<QQ", reg_id, ctypes.addressof(v)))

    set_reg(REG_PC, 0x40000000)
    set_reg(REG_X3, 0x50000000)

    run_map = mmap.mmap(vcpu, vcpu_mmap_sz, mmap.MAP_SHARED, mmap.PROT_READ | mmap.PROT_WRITE)
    fcntl.ioctl(vcpu, KVM_RUN, 0)

    exit_reason = struct.unpack_from("<I", run_map, 8)[0]
    mmio_addr, mmio_val, mmio_len, mmio_wr = struct.unpack_from("<QQIB", run_map, 32)
    print(f"KVM_RUN: reason={exit_reason}, addr={mmio_addr:#x}, val={mmio_val:#x}, len={mmio_len}, wr={mmio_wr}")
    assert exit_reason == KVM_EXIT_MMIO and mmio_addr == 0x50000000 and mmio_val == 0x1379 and mmio_wr == 1
    print("OK: ARM64 KVM EL2 hardware guest execution verified")
    return 0


if __name__ == "__main__":
    sys.exit(main())
