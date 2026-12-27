# lib/cbor

`cbor/Cbor` decodes CBOR (RFC 8949) in plain Rae: what WebAuthn and CTAP2 write (an attestation
object, the COSE key in authenticator data) and the rest of RFC 8949's data model except floats
and indefinite lengths. It is read the way `crypto/Der` reads DER: into a flat list of items in
pre-order, each item with its kind, its number, where it starts and ends in the bytes, and the
index of the item after it and everything inside it. Nothing is copied until asked for.

| function | what |
|---|---|
| `cborDecodeWhole(bytes)` | all of `bytes` as one item (bytes after it are an error) |
| `cborDecode(bytes, at, end)` | the one item at `at`, and `end`, the byte after it (what follows may be something else) |
| `cborItem(decoded, index)` | an item: `kind` (`CborKind`), `number`, `start`, `valueStart`, `end`, `next` |
| `cborChildren(decoded, index)` | an array's items, or a map's keys and values in turn |
| `cborMapInt(decoded, map, key)`, `cborMapText(decoded, bytes, map, key)` | a map's value for an integer or a text key |
| `cborInt(item)`, `cborBytes(bytes, item)`, `cborText(bytes, item)`, `cborEncoded(bytes, item)` | an integer, a string's bytes or text, the item's own encoding |
| `cborDiagnostic(decoded, bytes, index)` | RFC 8949 §8's diagnostic notation, for tests and logs |

Writing (0.4.331): `cborWriteHead`, `cborWriteInt`, `cborWriteBytes`, `cborWriteText`,
`cborWriteArray` and `cborWriteMap` (a head; the items follow), `cborWriteBool`, `cborWriteNull`,
each head in its shortest form (RFC 8949 §4.2.1), onto a `List(UInt8)`: a test's software
authenticator writes an attestation object with them.

`error` on the result says why an input was refused. Refused: floats, indefinite lengths, the
reserved values 28 to 30, a two-byte simple value under 32, integers past 63 bits (a 64-bit
`Int`), a string or container longer than its bytes, text that is not UTF-8, a map with a key
twice (RFC 8949 §5.6), more than 32 levels. Tags (major type 6) are read with their item and not
interpreted (`2(h'01...')` for a bignum). Lengths need not be in their shortest form: CTAP2's
canonical form is a rule for writers, and a signature covers the bytes as sent.

Case 1789 checks every example of RFC 8949's appendix A (each decoded to its diagnostic notation,
or refused with its reason) and what must be refused. `text/Base64` has base64url with no padding
(`base64UrlEncode`, `base64UrlDecode`; RFC 4648 §5), checked by the same case.
