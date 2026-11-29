#ifndef EXACT_PART_T1_CODEC_H
#define EXACT_PART_T1_CODEC_H

#include <cstdint>
#include <cstddef>
#include "T0_decls.h"
#include "C1_arith.h"

// M2.6 rows codec: fieldwise little-endian records, canonical decimals and tokens,
// fixed 750-byte base64 chunks, and zero pad bits give one spelling per payload.
// Inputs are readable NUL-terminated strings, stable throughout calls/callbacks;
// caller buffers have sufficient capacity and do not alias inputs or each other.
// Decoded Tile.materials[i] points into the caller's terrain_mat value. A token
// ends at ' ' or NUL: use detail::MaterialTokenLength; printing it with %s prints
// the rest of the list. Tile.name and tokens live as long as the caller's kv strings.
// DecodeRows writes no Tile, records, or material pointers unless it returns OK.
// With valid caller buffers, RowCounts returns OK iff DecodeRows would, and writes
// its four counts only on OK. EncodeRows/EncodeRowsEx call put only after all checks;
// put must consume/copy its temporary key/value strings during that call.
// Range failures return OUT_OF_RANGE; decode/version/canonical/material return
// BADINPUT. Caller errors return BADINPUT with decode Diag a = b = -1, tileId = 0.
// If supplied, Diag is untouched on OK; on failure spanId, sampleId, and generation are zero.
// Otherwise tileId comes from the last exact terrain_tile with valid int16 values,
// or is zero if none exists. All diagnostic a/b values saturate to int32.
// Diag (a,b): decode = (chunk byte offset or 0, key index; n for a missing key);
// version = (0, key index); range = (actual, violated limit); material = (first
// offending token offset, key index), or offset 16383 for exceeding the value cap.
// Canonical = (0, name key index), or (min(decoded, expected) bytes, last chunk index).
// Decode checks version first, then scans keys, checks required keys, parses values,
// and validates arrays in columns/spans/samples order; the first failure wins.
// Numeric tuple syntax precedes range checks. Record geometry is not validated;
// origin and step are limited only by their storage types. terrain_mat is capped
// at 16383 characters. Key-13 terrain_shade_<N|E|S|W> (optional chunk suffix) is
// accepted and skipped after codec keys. Other non-terrain keys may interleave.
// RowsCrc uses the last non-null value per exact name, with base keys in TC5 order:
// terrain_version, terrain_tile, terrain_origin, terrain_step, terrain_counts, terrain_mat;
// then cols/spans/samples chunks by ascending k. Only these keys are hashed, even on rejected rows.
// Round trips retain fit outside Tile and compare codec-owned rows; skipped keys need separate preservation.

namespace exact { namespace terrain { namespace detail {

inline constexpr uint32_t ROW_CHUNK_CHARS = 1000;
inline constexpr uint32_t ROW_MAT_VALUE_MAX = 16383;
inline constexpr const char* ROW_BASE_NAMES[] = { "", "classname", "name", "terrain_version",
    "terrain_tile", "terrain_origin", "terrain_step", "terrain_counts", "terrain_fit", "terrain_mat" };
inline constexpr const char* ROW_PREFIXES[] = { "terrain_cols_", "terrain_spans_", "terrain_samples_" };

inline bool RowEqual( const char* a, const char* b ) {
    if ( !a || !b ) { return a == b; }
    while ( *a && *a == *b ) { ++a; ++b; }
    return *a == *b;
}
inline size_t RowLength( const char* s ) { size_t n = 0; while ( s[n] ) { ++n; } return n; }
inline size_t RowBoundedLength( const char* s, size_t limit ) {
    size_t n = 0; while ( n < limit && s[n] ) { ++n; } return n;
}
inline const char* RowAfterPrefix( const char* s, const char* prefix ) {
    while ( *prefix ) { if ( *s++ != *prefix++ ) { return nullptr; } }
    return s;
}
inline int32_t RowClamp( uint64_t n ) { return n > 2147483647u ? 2147483647 : int32_t( n ); }
inline Status RowFailure( Diag* d, uint32_t tile, uint32_t code, int32_t a, int32_t b ) {
    if ( d ) { *d = Diag{ code, tile, 0, 0, 0, a, b }; }
    return code == DIAG_RANGE ? OUT_OF_RANGE : BADINPUT;
}
inline Status RowCallerFailure( Diag* d ) { return RowFailure( d, 0, DIAG_DECODE, -1, -1 ); }

// All material character classes live in this one constexpr predicate.
inline constexpr bool MaterialCharacter( unsigned char c, bool first ) {
    return ( c >= 'A' && c <= 'Z' ) || ( c >= 'a' && c <= 'z' ) || c == '_' ||
        ( !first && ( ( c >= '0' && c <= '9' ) || c == '/' || c == '.' || c == '-' ) );
}
inline uint32_t MaterialTokenLength( const char* token ) {
    uint32_t n = 0;
    if ( token ) { while ( token[n] && token[n] != ' ' && n != UINT32_MAX ) { ++n; } }
    return n;
}
inline constexpr bool MaterialTokenValid( const char* token, uint32_t length ) {
    if ( !token || !length ) { return false; }
    for ( uint32_t i = 0; i < length; ++i ) {
        if ( !MaterialCharacter( static_cast<unsigned char>( token[i] ), i == 0 ) ) { return false; }
    }
    return true;
}

inline int RowBase64Digit( unsigned char c ) {
    if ( c >= 'A' && c <= 'Z' ) { return c - 'A'; }
    if ( c >= 'a' && c <= 'z' ) { return c - 'a' + 26; }
    if ( c >= '0' && c <= '9' ) { return c - '0' + 52; }
    return c == '+' ? 62 : ( c == '/' ? 63 : -1 );
}
inline Status Base64Encode( const uint8_t* bytes, size_t count, char* text, size_t capacity, size_t* chars ) {
    if ( !chars || !text || ( count && !bytes ) || count > ( SIZE_MAX / 4 ) * 3 ) { return BADINPUT; }
    const size_t length = ( count / 3 + ( count % 3 != 0 ) ) * 4;
    if ( capacity <= length ) { return BADINPUT; }
    static constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t p = 0;
    for ( size_t i = 0; i < count; ) {
        const size_t left = count - i;
        const uint32_t a = bytes[i++];
        const uint32_t b = left > 1 ? bytes[i++] : 0;
        const uint32_t c = left > 2 ? bytes[i++] : 0;
        text[p++] = alphabet[a >> 2];
        text[p++] = alphabet[( ( a & 3 ) << 4 ) | ( b >> 4 )];
        text[p++] = left > 1 ? alphabet[( ( b & 15 ) << 2 ) | ( c >> 6 )] : '=';
        text[p++] = left > 2 ? alphabet[c & 63] : '=';
    }
    text[p] = 0; *chars = p; return OK;
}
inline bool RowBase64Length( const char* text, size_t chars, size_t* count ) {
    if ( ( chars && !text ) || chars % 4 ) { return false; }
    size_t result = 0;
    for ( size_t i = 0; i < chars; i += 4 ) {
        const int a = RowBase64Digit( static_cast<unsigned char>( text[i] ) );
        const int b = RowBase64Digit( static_cast<unsigned char>( text[i+1] ) );
        const int c = RowBase64Digit( static_cast<unsigned char>( text[i+2] ) );
        const int e = RowBase64Digit( static_cast<unsigned char>( text[i+3] ) );
        if ( a < 0 || b < 0 ) { return false; }
        if ( text[i+2] == '=' ) {
            if ( text[i+3] != '=' || i + 4 != chars || ( b & 15 ) ) { return false; }
            ++result;
        } else if ( text[i+3] == '=' ) {
            if ( c < 0 || i + 4 != chars || ( c & 3 ) ) { return false; }
            result += 2;
        } else {
            if ( c < 0 || e < 0 ) { return false; }
            result += 3;
        }
    }
    *count = result; return true;
}
inline Status Base64Decode( const char* text, size_t chars, uint8_t* bytes, size_t capacity, size_t* count ) {
    size_t length = 0;
    if ( !count || !RowBase64Length( text, chars, &length ) || capacity < length || ( length && !bytes ) ) {
        return BADINPUT;
    }
    size_t p = 0;
    for ( size_t i = 0; i < chars; i += 4 ) {
        const uint32_t a = uint32_t( RowBase64Digit( static_cast<unsigned char>( text[i] ) ) );
        const uint32_t b = uint32_t( RowBase64Digit( static_cast<unsigned char>( text[i+1] ) ) );
        bytes[p++] = uint8_t( ( a << 2 ) | ( b >> 4 ) );
        if ( text[i+2] != '=' ) {
            const uint32_t c = uint32_t( RowBase64Digit( static_cast<unsigned char>( text[i+2] ) ) );
            bytes[p++] = uint8_t( ( b << 4 ) | ( c >> 2 ) );
            if ( text[i+3] != '=' ) {
                const uint32_t e = uint32_t( RowBase64Digit( static_cast<unsigned char>( text[i+3] ) ) );
                bytes[p++] = uint8_t( ( c << 6 ) | e );
            }
        }
    }
    *count = length; return OK;
}

struct RowNumber { uint64_t magnitude; bool negative; };
inline bool RowNumbers( const char* s, uint32_t count, bool signedValues, RowNumber* out ) {
    if ( !s ) { return false; }
    for ( uint32_t i = 0; i < count; ++i ) {
        bool negative = false;
        if ( signedValues && *s == '-' ) { negative = true; ++s; }
        if ( *s < '0' || *s > '9' || ( negative && *s == '0' ) ) { return false; }
        const bool zero = *s == '0';
        uint64_t value = 0; uint32_t digits = 0;
        do {
            const uint32_t digit = uint32_t( *s++ - '0' );
            if ( digits < 20 && value <= ( UINT64_MAX - digit ) / 10 ) { value = value * 10 + digit; }
            else { value = UINT64_MAX; }
            if ( digits < 21 ) { ++digits; }
        } while ( *s >= '0' && *s <= '9' );
        if ( zero && digits != 1 ) { return false; }
        out[i] = RowNumber{ value, negative };
        if ( i + 1 == count ) { if ( *s ) { return false; } }
        else { if ( *s != ' ' ) { return false; } ++s; }
    }
    return true;
}
inline int32_t RowNumberClamp( RowNumber v ) {
    if ( !v.negative ) { return RowClamp( v.magnitude ); }
    return v.magnitude >= UINT64_C(2147483648) ? ( -2147483647 - 1 ) : -int32_t( v.magnitude );
}
inline bool RowInRange( RowNumber v, int64_t low, uint64_t high ) {
    return v.negative ? ( low < 0 && v.magnitude <= uint64_t( -low ) ) : v.magnitude <= high;
}
inline int32_t RowSigned16( uint32_t value ) { return value < 32768 ? int32_t( value ) : int32_t( value ) - 65536; }
inline char* RowUnsignedText( char* p, uint64_t value ) {
    char reverse[20]; uint32_t n = 0;
    do { reverse[n++] = char( '0' + value % 10 ); value /= 10; } while ( value );
    while ( n ) { *p++ = reverse[--n]; } *p = 0; return p;
}
inline char* RowSignedText( char* p, int32_t value ) {
    if ( value < 0 ) { *p++ = '-'; return RowUnsignedText( p, uint64_t( -int64_t( value ) ) ); }
    return RowUnsignedText( p, uint32_t( value ) );
}
inline char* RowCopyText( char* p, const char* s ) { while ( *s ) { *p++ = *s++; } *p = 0; return p; }
inline void RowName( uint32_t tile, char* name ) {
    char* p = RowCopyText( name, "terrain_x" );
    p = RowSignedText( p, RowSigned16( tile & 65535 ) ); p = RowCopyText( p, "_y" );
    RowSignedText( p, RowSigned16( tile >> 16 ) );
}
inline bool RowSuffix( const char* s, uint64_t* index ) {
    if ( !s || *s < '0' || *s > '9' ) { return false; }
    const bool zero = *s == '0'; uint32_t digits = 0; uint64_t k = 0;
    do { if ( ++digits > 10 ) { return false; } k = k * 10 + uint32_t( *s++ - '0' ); }
    while ( *s >= '0' && *s <= '9' );
    if ( *s || ( zero && digits != 1 ) ) { return false; } *index = k; return true;
}
inline int RowClass( const char* key, uint64_t* k ) {
    for ( int r = 1; r <= 9; ++r ) { if ( RowEqual( key, ROW_BASE_NAMES[r] ) ) { return r; } }
    for ( int a = 0; a < 3; ++a ) {
        if ( RowSuffix( RowAfterPrefix( key, ROW_PREFIXES[a] ), k ) ) { return 10 + a; }
    }
    const char* shade = RowAfterPrefix( key, "terrain_shade_" );
    if ( shade && ( *shade == 'N' || *shade == 'E' || *shade == 'S' || *shade == 'W' ) &&
        ( !shade[1] || ( shade[1] == '_' && RowSuffix( shade + 2, k ) ) ) ) { return 13; }
    static constexpr char terrain[] = "terrain_";
    for ( uint32_t i = 0; i < 8; ++i ) {
        unsigned char c = static_cast<unsigned char>( key[i] );
        if ( c >= 'A' && c <= 'Z' ) { c = static_cast<unsigned char>( c + ( 'a' - 'A' ) ); }
        if ( c != static_cast<unsigned char>( terrain[i] ) ) { return 0; }
    }
    return -1;
}
inline uint32_t RowProvenance( const KeyValue* kv, uint32_t n ) {
    uint32_t tile = 0;
    for ( uint32_t i = 0; i < n; ++i ) {
        RowNumber v[2];
        if ( RowEqual( kv[i].key, "terrain_tile" ) && RowNumbers( kv[i].value, 2, true, v ) &&
            RowInRange( v[0], -32768, 32767 ) && RowInRange( v[1], -32768, 32767 ) ) {
            tile = ( uint32_t( uint16_t( RowNumberClamp( v[1] ) ) ) << 16 ) | uint16_t( RowNumberClamp( v[0] ) );
        }
    }
    return tile;
}

struct RowGroup { uint32_t first, last, count; };
struct RowParsed { Tile tile; uint32_t base[10]; RowGroup group[3]; };
inline Status RowReadNumbers( const KeyValue* kv, uint32_t index, uint32_t count, bool signedValues,
    int64_t low, uint64_t high, RowNumber* values, uint32_t tile, Diag* d ) {
    if ( !RowNumbers( kv[index].value, count, signedValues, values ) ) {
        return RowFailure( d, tile, DIAG_DECODE, 0, RowClamp( index ) );
    }
    for ( uint32_t i = 0; i < count; ++i ) {
        if ( !RowInRange( values[i], low, high ) ) {
            return RowFailure( d, tile, DIAG_RANGE, RowNumberClamp( values[i] ),
                values[i].negative ? int32_t( low ) : RowClamp( high ) );
        }
    }
    return OK;
}
inline bool RowChunkMatch( const KeyValue& kv, const char* prefix, uint64_t* k ) {
    return kv.key && kv.value && RowSuffix( RowAfterPrefix( kv.key, prefix ), k );
}
inline Status RowValidateGroup( const KeyValue* kv, const RowGroup& g, const char* prefix, uint64_t expected,
    uint32_t countsIndex, uint32_t tile, Diag* d ) {
    const uint64_t need = expected / 750 + ( expected % 750 != 0 );
    if ( g.count < need ) { return RowFailure( d, tile, DIAG_DECODE, RowClamp( uint64_t( g.count ) * 750 ),
        RowClamp( g.count ? g.last : countsIndex ) ); }
    uint64_t length = 0;
    // Cardinality failures precede inspecting any base64, including an earlier bad chunk.
    if ( g.count > need ) {
        for ( uint32_t i = g.first; ; ++i ) {
            uint64_t k = 0;
            if ( RowChunkMatch( kv[i], prefix, &k ) && k == need ) {
                return RowFailure( d, tile, DIAG_DECODE, RowClamp( need * 750 ), RowClamp( i ) );
            }
            if ( i == g.last ) { break; }
        }
    }
    if ( g.count ) {
        for ( uint32_t i = g.first; ; ++i ) {
            uint64_t k = 0;
            if ( RowChunkMatch( kv[i], prefix, &k ) ) {
                const size_t chars = RowBoundedLength( kv[i].value, ROW_CHUNK_CHARS + 1 ); size_t bytes = 0;
                if ( chars < 4 || chars > ROW_CHUNK_CHARS ||
                    ( k + 1 < need && chars != ROW_CHUNK_CHARS ) ||
                    !RowBase64Length( kv[i].value, chars, &bytes ) || ( k + 1 < need && bytes != 750 ) ) {
                    return RowFailure( d, tile, DIAG_DECODE, RowClamp( k * 750 ), RowClamp( i ) );
                }
                length += bytes;
            }
            if ( i == g.last ) { break; }
        }
    }
    if ( length != expected ) { return RowFailure( d, tile, DIAG_CANONICAL,
        RowClamp( length < expected ? length : expected ), RowClamp( g.last ) ); }
    return OK;
}

inline Status RowValidate( const KeyValue* kv, uint32_t n, RowParsed* parsed, Diag* d ) {
    if ( !kv && n ) { return RowCallerFailure( d ); }
    const uint32_t tile = RowProvenance( kv, n );
    uint32_t lastVersion = n;
    for ( uint32_t i = 0; i < n; ++i ) { if ( RowEqual( kv[i].key, "terrain_version" ) ) { lastVersion = i; } }
    RowNumber numbers[3];
    if ( lastVersion != n && RowNumbers( kv[lastVersion].value, 1, false, numbers ) &&
        !RowEqual( kv[lastVersion].value, "1" ) ) {
        return RowFailure( d, tile, DIAG_VERSION, 0, RowClamp( lastVersion ) );
    }
    RowParsed p{};
    for ( uint32_t i = 0; i < 10; ++i ) { p.base[i] = n; }
    int previous = 0; uint64_t previousK = 0;
    for ( uint32_t i = 0; i < n; ++i ) {
        if ( !kv[i].key || !kv[i].value ) { return RowFailure( d, tile, DIAG_DECODE, 0, RowClamp( i ) ); }
        uint64_t k = 0; const int rank = RowClass( kv[i].key, &k );
        if ( rank < 0 ) { return RowFailure( d, tile, DIAG_DECODE, 0, RowClamp( i ) ); }
        if ( !rank ) { continue; }
        if ( ( rank <= 9 && p.base[rank] != n ) || rank < previous ||
            ( rank == previous && rank != 13 && ( rank <= 9 || k <= previousK ) ) ) {
            return RowFailure( d, tile, DIAG_DECODE, 0, RowClamp( i ) );
        }
        if ( rank <= 9 ) { p.base[rank] = i; }
        else if ( rank <= 12 ) {
            RowGroup& g = p.group[rank-10];
            if ( k != g.count ) { return RowFailure( d, tile, DIAG_DECODE, RowClamp( uint64_t( g.count ) * 750 ), RowClamp( i ) ); }
            if ( !g.count ) { g.first = i; } g.last = i; ++g.count;
        }
        previous = rank; previousK = k;
    }
    for ( uint32_t r = 1; r <= 9; ++r ) {
        if ( r != 8 && p.base[r] == n ) { return RowFailure( d, tile, DIAG_DECODE, 0, RowClamp( n ) ); }
    }
    if ( !RowEqual( kv[p.base[1]].value, "func_terrain" ) ) {
        return RowFailure( d, tile, DIAG_DECODE, 0, RowClamp( p.base[1] ) );
    }
    if ( !RowEqual( kv[p.base[3]].value, "1" ) ) { return RowFailure( d, tile, DIAG_DECODE, 0, RowClamp( p.base[3] ) ); }
    Status status = RowReadNumbers( kv, p.base[4], 2, true, -32768, 32767, numbers, tile, d );
    if ( status != OK ) { return status; }
    p.tile.tileId = ( uint32_t( uint16_t( RowNumberClamp( numbers[1] ) ) ) << 16 ) | uint16_t( RowNumberClamp( numbers[0] ) );
    char name[40]; RowName( p.tile.tileId, name );
    if ( !RowEqual( name, kv[p.base[2]].value ) ) { return RowFailure( d, tile, DIAG_CANONICAL, 0, RowClamp( p.base[2] ) ); }
    p.tile.name = kv[p.base[2]].value;
    status = RowReadNumbers( kv, p.base[5], 3, true, -INT64_C(2147483648), 2147483647, numbers, tile, d );
    if ( status != OK ) { return status; }
    for ( uint32_t j = 0; j < 3; ++j ) { p.tile.origin[j] = RowNumberClamp( numbers[j] ); }
    status = RowReadNumbers( kv, p.base[6], 1, false, 0, 65535, numbers, tile, d );
    if ( status != OK ) { return status; } p.tile.step = uint16_t( numbers[0].magnitude );
    status = RowReadNumbers( kv, p.base[7], 3, false, 0, UINT32_MAX, numbers, tile, d );
    if ( status != OK ) { return status; }
    p.tile.numCols = uint32_t( numbers[0].magnitude ); p.tile.numSpans = uint32_t( numbers[1].magnitude );
    p.tile.numSamples = uint32_t( numbers[2].magnitude );
    if ( p.base[8] != n ) {
        status = RowReadNumbers( kv, p.base[8], 1, false, 0, 64, numbers, tile, d );
        if ( status != OK ) { return status; }
    }
    const char* mat = kv[p.base[9]].value;
    if ( RowBoundedLength( mat, ROW_MAT_VALUE_MAX + 1 ) > ROW_MAT_VALUE_MAX ) {
        return RowFailure( d, tile, DIAG_MATERIAL, ROW_MAT_VALUE_MAX, RowClamp( p.base[9] ) );
    }
    uint32_t offset = 0;
    for ( ;; ) {
        const uint32_t len = MaterialTokenLength( mat + offset );
        if ( p.tile.numMaterials == TERRAIN_MAX_MATERIALS || !MaterialTokenValid( mat + offset, len ) ) {
            return RowFailure( d, tile, DIAG_MATERIAL, int32_t( offset ), RowClamp( p.base[9] ) );
        }
        ++p.tile.numMaterials; offset += len;
        if ( !mat[offset] ) { break; } ++offset;
    }
    const uint64_t expected[3] = { uint64_t( p.tile.numCols ) * 16, uint64_t( p.tile.numSpans ) * 32,
        uint64_t( p.tile.numSamples ) * 16 };
    for ( uint32_t a = 0; a < 3; ++a ) {
        status = RowValidateGroup( kv, p.group[a], ROW_PREFIXES[a], expected[a], p.base[7], tile, d );
        if ( status != OK ) { return status; }
    }
    *parsed = p; return OK;
}

// Explicit field packing; no object representation or native byte order is read.
inline void RowPutLE( uint8_t* p, uint32_t value, uint32_t width ) {
    for ( uint32_t j = 0; j < width; ++j ) { p[j] = uint8_t( value >> ( 8 * j ) ); }
}
inline uint32_t RowGetLE( const uint8_t* p, uint32_t width ) {
    uint32_t value = 0; for ( uint32_t j = 0; j < width; ++j ) { value |= uint32_t( p[j] ) << ( 8 * j ); } return value;
}
inline void RowPack( const Column& c, uint8_t* p ) {
    RowPutLE( p, c.first[0], 2 ); RowPutLE( p+2, c.first[1], 2 );
    p[4] = c.count[0]; p[5] = c.count[1]; p[6] = c.diagonal; p[7] = c.flags;
    RowPutLE( p+8, c.generation, 4 ); RowPutLE( p+12, c.reserved, 4 );
}
inline void RowPack( const Span& s, uint8_t* p ) {
    RowPutLE( p, s.id, 4 ); RowPutLE( p+4, s.generation, 4 );
    for ( uint32_t j = 0; j < 6; ++j ) { RowPutLE( p+8+2*j, s.sample[j], 2 ); }
    for ( uint32_t j = 0; j < 3; ++j ) { RowPutLE( p+20+2*j, s.material[j], 2 ); }
    RowPutLE( p+26, s.flags, 2 ); RowPutLE( p+28, uint16_t( s.lotag ), 2 ); RowPutLE( p+30, uint16_t( s.hitag ), 2 );
}
inline void RowPack( const Sample& s, uint8_t* p ) {
    RowPutLE( p, s.id, 4 ); RowPutLE( p+4, s.generation, 4 );
    RowPutLE( p+8, uint16_t( s.x ), 2 ); RowPutLE( p+10, uint16_t( s.y ), 2 ); RowPutLE( p+12, uint16_t( s.z ), 2 );
    p[14] = s.blend; p[15] = s.flags;
}
inline void RowUnpack( const uint8_t* p, Column& c ) {
    c.first[0] = uint16_t( RowGetLE( p, 2 ) ); c.first[1] = uint16_t( RowGetLE( p+2, 2 ) );
    c.count[0] = p[4]; c.count[1] = p[5]; c.diagonal = p[6]; c.flags = p[7];
    c.generation = RowGetLE( p+8, 4 ); c.reserved = RowGetLE( p+12, 4 );
}
inline void RowUnpack( const uint8_t* p, Span& s ) {
    s.id = RowGetLE( p, 4 ); s.generation = RowGetLE( p+4, 4 );
    for ( uint32_t j = 0; j < 6; ++j ) { s.sample[j] = uint16_t( RowGetLE( p+8+2*j, 2 ) ); }
    for ( uint32_t j = 0; j < 3; ++j ) { s.material[j] = uint16_t( RowGetLE( p+20+2*j, 2 ) ); }
    s.flags = uint16_t( RowGetLE( p+26, 2 ) ); s.lotag = int16_t( RowSigned16( RowGetLE( p+28, 2 ) ) );
    s.hitag = int16_t( RowSigned16( RowGetLE( p+30, 2 ) ) );
}
inline void RowUnpack( const uint8_t* p, Sample& s ) {
    s.id = RowGetLE( p, 4 ); s.generation = RowGetLE( p+4, 4 );
    s.x = int16_t( RowSigned16( RowGetLE( p+8, 2 ) ) ); s.y = int16_t( RowSigned16( RowGetLE( p+10, 2 ) ) );
    s.z = int16_t( RowSigned16( RowGetLE( p+12, 2 ) ) ); s.blend = p[14]; s.flags = p[15];
}

struct RowChunkWriter {
    const Writer& writer; const char* prefix; uint64_t index; uint32_t used; uint8_t bytes[750];
    inline void Flush() {
        if ( !used ) { return; }
        char text[ROW_CHUNK_CHARS+1], key[64]; size_t chars = 0;
        Base64Encode( bytes, used, text, sizeof( text ), &chars );
        RowUnsignedText( RowCopyText( key, prefix ), index++ ); writer.put( writer.user, key, text ); used = 0;
    }
    inline void Append( const uint8_t* data, size_t count ) {
        for ( size_t i = 0; i < count; ++i ) { bytes[used++] = data[i]; if ( used == 750 ) { Flush(); } }
    }
};
template< class Record > inline void RowEncodeRecords( const Record* records, uint32_t count, uint32_t size,
    const char* prefix, const Writer& w ) {
    RowChunkWriter chunks{ w, prefix, 0, 0, {} }; uint8_t record[32];
    for ( uint32_t i = 0; i < count; ++i ) { RowPack( records[i], record ); chunks.Append( record, size ); }
    chunks.Flush();
}
template< class Record > struct RowRecordSink {
    Record* records; uint32_t size, used, index; uint8_t record[32];
    inline void Append( const uint8_t* data, size_t count ) {
        for ( size_t i = 0; i < count; ++i ) {
            record[used++] = data[i];
            if ( used == size ) { RowUnpack( record, records[index++] ); used = 0; }
        }
    }
};
struct RowRawSink {
    uint8_t* bytes; size_t used;
    inline void Append( const uint8_t* data, size_t count ) {
        for ( size_t i = 0; i < count; ++i ) { bytes[used++] = data[i]; }
    }
};
template< class Sink > inline void RowDecodeGroup( const KeyValue* kv, const RowGroup& g, const char* prefix, Sink& sink ) {
    if ( !g.count ) { return; } uint8_t bytes[750];
    for ( uint32_t i = g.first; ; ++i ) {
        uint64_t k = 0;
        if ( RowChunkMatch( kv[i], prefix, &k ) ) {
            size_t length = 0; Base64Decode( kv[i].value, RowLength( kv[i].value ), bytes, sizeof( bytes ), &length );
            sink.Append( bytes, length );
        }
        if ( i == g.last ) { break; }
    }
}
// Raw helpers take only chunk rows, and an exact expected byte count on decode.
// Prefix length <= 43 leaves room for the chunk index and NUL. Raw encoding is
// bounded to UINT32_MAX rows, matching the decode helper's row-count domain.
inline Status EncodeRawChunks( const uint8_t* bytes, size_t count, const char* prefix, const Writer& w ) {
    if ( !w.put || !prefix || RowBoundedLength( prefix, 44 ) > 43 ||
        count > uint64_t( UINT32_MAX ) * 750 || ( count && !bytes ) ) { return BADINPUT; }
    RowChunkWriter chunks{ w, prefix, 0, 0, {} }; chunks.Append( bytes, count ); chunks.Flush(); return OK;
}
inline Status DecodeRawChunks( const KeyValue* kv, uint32_t n, const char* prefix, uint8_t* out, size_t bytes ) {
    if ( ( n && !kv ) || !prefix || ( bytes && !out ) ) { return BADINPUT; }
    RowGroup group{ 0, n ? n-1 : 0, n };
    for ( uint32_t i = 0; i < n; ++i ) {
        uint64_t k = 0; if ( !RowChunkMatch( kv[i], prefix, &k ) || k != i ) { return BADINPUT; }
    }
    const Status status = RowValidateGroup( kv, group, prefix, bytes, 0, 0, nullptr );
    if ( status != OK ) { return status; }
    RowRawSink sink{ out, 0 }; RowDecodeGroup( kv, group, prefix, sink ); return OK;
}

inline uint32_t RowHashPair( uint32_t crc, const KeyValue& kv ) {
    // Including the string terminators is exactly key,NUL,value,NUL.
    crc = Crc32( crc, kv.key, RowLength( kv.key ) + 1 );
    return Crc32( crc, kv.value, RowLength( kv.value ) + 1 );
}

} // namespace detail

inline Status RowCounts( const KeyValue* kv, uint32_t n, uint32_t* cols, uint32_t* spans, uint32_t* samples, uint32_t* materials ) {
    if ( !cols || !spans || !samples || !materials ) { return BADINPUT; }
    detail::RowParsed parsed{}; const Status status = detail::RowValidate( kv, n, &parsed, nullptr );
    if ( status != OK ) { return status; }
    *cols = parsed.tile.numCols; *spans = parsed.tile.numSpans; *samples = parsed.tile.numSamples;
    *materials = parsed.tile.numMaterials; return OK;
}
inline Status DecodeRowsDiag( const KeyValue* kv, uint32_t n, Tile* out, Column* cols, Span* spans, Sample* samples, const char** mats,
    Diag* d ) {
    if ( !out || !mats || ( !kv && n ) ) { return detail::RowCallerFailure( d ); }
    detail::RowParsed p{}; const Status status = detail::RowValidate( kv, n, &p, d );
    if ( status != OK ) { return status; }
    if ( ( p.tile.numCols && !cols ) || ( p.tile.numSpans && !spans ) || ( p.tile.numSamples && !samples ) ) {
        return detail::RowCallerFailure( d );
    }
    detail::RowRecordSink<Column> c{ cols, 16, 0, 0, {} };
    detail::RowRecordSink<Span> s{ spans, 32, 0, 0, {} };
    detail::RowRecordSink<Sample> v{ samples, 16, 0, 0, {} };
    detail::RowDecodeGroup( kv, p.group[0], detail::ROW_PREFIXES[0], c );
    detail::RowDecodeGroup( kv, p.group[1], detail::ROW_PREFIXES[1], s );
    detail::RowDecodeGroup( kv, p.group[2], detail::ROW_PREFIXES[2], v );
    const char* token = kv[p.base[9]].value;
    for ( uint32_t i = 0; i < p.tile.numMaterials; ++i ) {
        mats[i] = token; token += detail::MaterialTokenLength( token ); if ( *token ) { ++token; }
    }
    p.tile.cols = cols; p.tile.spans = spans; p.tile.samples = samples; p.tile.materials = mats;
    *out = p.tile; return OK;
}
inline Status DecodeRows( const KeyValue* kv, uint32_t n, Tile* out, Column* cols, Span* spans, Sample* samples, const char** mats ) {
    return DecodeRowsDiag( kv, n, out, cols, spans, samples, mats, nullptr );
}
inline Status EncodeRowsEx( const Tile& t, int32_t fit, const Writer& w ) {
    if ( !w.put || fit > 64 || !t.numMaterials || t.numMaterials > TERRAIN_MAX_MATERIALS || !t.materials ||
        ( t.numCols && !t.cols ) || ( t.numSpans && !t.spans ) || ( t.numSamples && !t.samples ) ) { return BADINPUT; }
    char name[40]; detail::RowName( t.tileId, name );
    if ( t.name && !detail::RowEqual( name, t.name ) ) { return BADINPUT; }
    char material[detail::ROW_MAT_VALUE_MAX+1]; uint32_t used = 0;
    for ( uint32_t i = 0; i < t.numMaterials; ++i ) {
        const char* token = t.materials[i]; if ( !token ) { return BADINPUT; }
        uint32_t len = 0;
        while ( len <= detail::ROW_MAT_VALUE_MAX && token[len] && token[len] != ' ' ) { ++len; }
        if ( len > detail::ROW_MAT_VALUE_MAX || !detail::MaterialTokenValid( token, len ) ||
            uint64_t( used ) + len + ( i != 0 ) > detail::ROW_MAT_VALUE_MAX ) { return BADINPUT; }
        if ( i ) { material[used++] = ' '; }
        for ( uint32_t j = 0; j < len; ++j ) { material[used++] = token[j]; }
    }
    material[used] = 0;
    // No fallible operation below this line; Writer pointers live for each call only.
    w.put( w.user, "classname", "func_terrain" ); w.put( w.user, "name", name );
    w.put( w.user, "terrain_version", "1" );
    char value[64]; char* p = detail::RowSignedText( value, detail::RowSigned16( t.tileId & 65535 ) );
    *p++ = ' '; detail::RowSignedText( p, detail::RowSigned16( t.tileId >> 16 ) ); w.put( w.user, "terrain_tile", value );
    p = value;
    for ( uint32_t j = 0; j < 3; ++j ) { if ( j ) { *p++ = ' '; } p = detail::RowSignedText( p, t.origin[j] ); }
    w.put( w.user, "terrain_origin", value ); detail::RowUnsignedText( value, t.step ); w.put( w.user, "terrain_step", value );
    p = detail::RowUnsignedText( value, t.numCols ); *p++ = ' '; p = detail::RowUnsignedText( p, t.numSpans );
    *p++ = ' '; detail::RowUnsignedText( p, t.numSamples ); w.put( w.user, "terrain_counts", value );
    if ( fit >= 0 ) { detail::RowUnsignedText( value, uint32_t( fit ) ); w.put( w.user, "terrain_fit", value ); }
    w.put( w.user, "terrain_mat", material );
    detail::RowEncodeRecords( t.cols, t.numCols, 16, detail::ROW_PREFIXES[0], w );
    detail::RowEncodeRecords( t.spans, t.numSpans, 32, detail::ROW_PREFIXES[1], w );
    detail::RowEncodeRecords( t.samples, t.numSamples, 16, detail::ROW_PREFIXES[2], w ); return OK;
}
inline Status EncodeRows( const Tile& t, const Writer& w ) { return EncodeRowsEx( t, -1, w ); }

inline uint32_t RowsCrc( const KeyValue* kv, uint32_t n ) {
    if ( !kv || !n ) { return 0; }
    uint32_t crc = 0;
    static constexpr uint32_t yes[] = { 3, 4, 5, 6, 7, 9 };
    for ( uint32_t r : yes ) {
        uint32_t last = n;
        for ( uint32_t i = 0; i < n; ++i ) {
            if ( kv[i].key && kv[i].value && detail::RowEqual( kv[i].key, detail::ROW_BASE_NAMES[r] ) ) { last = i; }
        }
        if ( last != n ) { crc = detail::RowHashPair( crc, kv[last] ); }
    }
    for ( uint32_t a = 0; a < 3; ++a ) {
        bool ascending = true, seen = false; uint64_t previous = 0;
        for ( uint32_t i = 0; i < n; ++i ) {
            uint64_t k = 0;
            if ( detail::RowChunkMatch( kv[i], detail::ROW_PREFIXES[a], &k ) ) {
                if ( seen && k <= previous ) { ascending = false; break; } previous = k; seen = true;
            }
        }
        if ( ascending ) {
            for ( uint32_t i = 0; i < n; ++i ) {
                uint64_t k = 0;
                if ( detail::RowChunkMatch( kv[i], detail::ROW_PREFIXES[a], &k ) ) { crc = detail::RowHashPair( crc, kv[i] ); }
            }
        } else {
            // Repeated selection is reserved for nonascending/repeated chunk names.
            bool havePrevious = false; uint64_t lower = 0;
            for ( ;; ) {
                uint64_t best = UINT64_MAX; uint32_t last = n;
                for ( uint32_t i = 0; i < n; ++i ) {
                    uint64_t k = 0;
                    if ( detail::RowChunkMatch( kv[i], detail::ROW_PREFIXES[a], &k ) &&
                        ( !havePrevious || k > lower ) && k <= best ) { best = k; last = i; }
                }
                if ( last == n ) { break; } crc = detail::RowHashPair( crc, kv[last] ); lower = best; havePrevious = true;
            }
        }
    }
    return crc;
}

}} // namespace exact::terrain
#endif // EXACT_PART_T1_CODEC_H
