#!/usr/bin/env python3
"""Exercise production native validation bodies with OpenSSL integer adapters.

This is a host mathematical/control-flow regression, not an ARM/mbedTLS ABI
test or a live authentication test. The native compile gate covers that ABI.
"""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / "source/mtproto/auth.cpp").read_text()
guards = source[source.index("constexpr const char* kKnownDhPrimeHex ="):
                source.index("bool is_safe_dh_value(")]
compute = source[source.index("bool compute_password_srp("):]
pre_kdf = compute[:compute.index("std::vector<std::uint8_t> password_bytes")]
assert "!is_safe_dh_prime(prime, error)" in pre_kdf
assert "!is_valid_dh_generator(password.g, prime)" in pre_kdf
assert "!is_safe_dh_value(B, prime)" in pre_kdf

adapter = r'''
#include <openssl/bn.h>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
using mbedtls_mpi_uint = BN_ULONG;
struct Mpi { BIGNUM* value=BN_new(); ~Mpi(){BN_free(value);} };
int mpi_random(void*, unsigned char*, size_t){return -1;}
int mbedtls_mpi_bitlen(BIGNUM* const* p){return BN_num_bits(*p);}
int mbedtls_mpi_cmp_int(BIGNUM* const* p,BN_ULONG n){Mpi v;BN_set_word(v.value,n);return BN_cmp(*p,v.value);}
int mbedtls_mpi_get_bit(BIGNUM* const* p,int n){return BN_is_bit_set(*p,n);}
int mbedtls_mpi_write_binary(BIGNUM* const* p,unsigned char* b,size_t n){return BN_bn2binpad(*p,b,n)==int(n)?0:-1;}
int mbedtls_mpi_copy(BIGNUM** p,BIGNUM* const* a){return BN_copy(*p,*a)?0:-1;}
int mbedtls_mpi_sub_int(BIGNUM** p,BIGNUM* const* a,BN_ULONG n){if(!BN_copy(*p,*a))return -1;return BN_sub_word(*p,n)?0:-1;}
int mbedtls_mpi_shift_r(BIGNUM** p,int n){return BN_rshift(*p,*p,n)?0:-1;}
int primality_calls=0;
int mbedtls_mpi_is_prime_ext(BIGNUM* const* p,int,int(*)(void*,unsigned char*,size_t),void*){
 ++primality_calls;auto* c=BN_CTX_new();int r=BN_check_prime(*p,c,nullptr);BN_CTX_free(c);return r==1?0:-1;
}
int mbedtls_mpi_mod_int(BN_ULONG* r,BIGNUM* const* p,BN_ULONG m){*r=BN_mod_word(*p,m);return *r==static_cast<BN_ULONG>(-1)?-1:0;}
bool decode_hex(const char* s,std::vector<std::uint8_t>& b){
 b.clear();while(*s){unsigned n=0;if(std::sscanf(s,"%2x",&n)!=1)return false;b.push_back(n);s+=2;}return true;
}
'''

cases = r'''
int main(){
 std::string error;Mpi p;
 assert(BN_hex2bn(&p.value,kKnownDhPrimeHex)>0);
 assert(is_safe_dh_prime(p,error)&&primality_calls==0);
 assert(is_valid_dh_generator(3,p));
 assert(!is_valid_dh_generator(1,p)&&!is_valid_dh_generator(8,p));
 // Every permitted generator must agree with Euler's criterion for this
 // safe prime; this catches missing/wrong residue conditions independently.
 auto* ctx=BN_CTX_new();Mpi exponent,g,power;
 BN_copy(exponent.value,p.value);BN_sub_word(exponent.value,1);BN_rshift1(exponent.value,exponent.value);
 for(int n=2;n<=7;++n){BN_set_word(g.value,n);BN_mod_exp(power.value,g.value,exponent.value,p.value,ctx);
   assert(is_valid_dh_generator(n,p)==bool(BN_is_one(power.value)));}
 BN_CTX_free(ctx);
 // A different standard safe prime exercises both actual primality calls,
 // not just the Telegram known-prime fast path.
 BN_get_rfc3526_prime_2048(p.value);primality_calls=0;
 assert(is_safe_dh_prime(p,error)&&primality_calls==2);
 assert(is_valid_dh_generator(2,p));
 BN_zero(p.value);BN_set_bit(p.value,2047);BN_add_word(p.value,1);
 assert(BN_mod_word(p.value,3)==0);assert(!is_safe_dh_prime(p,error));
 BN_sub_word(p.value,1);assert(!is_safe_dh_prime(p,error));
 BN_zero(p.value);BN_set_bit(p.value,1023);BN_add_word(p.value,1);
 assert(!is_safe_dh_prime(p,error));
 // Prime p with composite (p-1)/2, deterministic scan from 2^2047+1.
 BN_zero(p.value);BN_set_bit(p.value,2047);BN_add_word(p.value,1);
 ctx=BN_CTX_new();Mpi q;
 for(;;){BN_add_word(p.value,2);if(BN_check_prime(p.value,ctx,nullptr)!=1)continue;
   BN_copy(q.value,p.value);BN_sub_word(q.value,1);BN_rshift1(q.value,q.value);
   if(BN_check_prime(q.value,ctx,nullptr)!=1)break;}
 BN_CTX_free(ctx);primality_calls=0;
 assert(!is_safe_dh_prime(p,error)&&primality_calls==2);
 std::puts("PASS: SRP pre-KDF safe-prime/g/B guards; known/rotated prime, composite p/q, bit length and generator residues (host integer adapter)");
}
'''

with tempfile.TemporaryDirectory(prefix="tg3ds-srp-guards-") as out:
    cpp = Path(out) / "guards.cpp"
    cpp.write_text(adapter + guards + cases)
    flags = shlex.split(subprocess.check_output(
        ["pkg-config", "--cflags", "--libs", "openssl"], text=True))
    binary = Path(out) / "guards"
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-O0", "-Wall",
                    "-Wextra", "-Werror", "-fsanitize=undefined",
                    "-fno-sanitize-recover=all", str(cpp), *flags, "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
