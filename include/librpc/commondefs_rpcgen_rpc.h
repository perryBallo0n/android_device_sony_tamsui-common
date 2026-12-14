#ifndef _COMMONDEFS_RPCGEN_RPC_H
#define _COMMONDEFS_RPCGEN_RPC_H

#include <stdint.h>
#include <rpc/rpc.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef bool_t rpc_boolean;
typedef unsigned char rpc_uint8;
typedef signed char rpc_int8;
typedef unsigned char rpc_byte;
typedef unsigned short rpc_uint16;
typedef short rpc_int16;
typedef short rpc_int2;
typedef unsigned short rpc_word;
typedef unsigned int rpc_uint32;
typedef int rpc_int32;
typedef int rpc_int4;
typedef unsigned int rpc_dword;
typedef uint64_t rpc_uint64;
typedef int64_t rpc_int64;
typedef uint64_t rpc_qword;

extern bool_t xdr_rpc_boolean(XDR *xdrs, rpc_boolean *objp);
extern bool_t xdr_rpc_byte(XDR *xdrs, rpc_byte *objp);
extern bool_t xdr_rpc_uint8(XDR *xdrs, rpc_uint8 *objp);
extern bool_t xdr_rpc_int8(XDR *xdrs, rpc_int8 *objp);
extern bool_t xdr_rpc_uint16(XDR *xdrs, rpc_uint16 *objp);
extern bool_t xdr_rpc_int16(XDR *xdrs, rpc_int16 *objp);
extern bool_t xdr_rpc_int2(XDR *xdrs, rpc_int2 *objp);
extern bool_t xdr_rpc_word(XDR *xdrs, rpc_word *objp);
extern bool_t xdr_rpc_uint32(XDR *xdrs, rpc_uint32 *objp);
extern bool_t xdr_rpc_int32(XDR *xdrs, rpc_int32 *objp);
extern bool_t xdr_rpc_int4(XDR *xdrs, rpc_int4 *objp);
extern bool_t xdr_rpc_dword(XDR *xdrs, rpc_dword *objp);
extern bool_t xdr_rpc_uint64(XDR *xdrs, rpc_uint64 *objp);
extern bool_t xdr_rpc_int64(XDR *xdrs, rpc_int64 *objp);
extern bool_t xdr_rpc_qword(XDR *xdrs, rpc_qword *objp);

#ifdef __cplusplus
}
#endif

#endif
