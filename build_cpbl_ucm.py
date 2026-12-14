import sys
import re
import struct
import lz0_enc

def parse_ucm(filename, is_gb18030):
    """Parses an ICU .ucm file into single-byte, multi-byte (2, 3, 4 bytes), and GB18030 linear maps."""
    sbcs_map = {}       # single-byte: int -> uc_val
    mb_map = {}         # multi-byte: tuple(bytes) -> uc_val
    wc2mb = {}          # uc_val -> mb int representation (for 1 or 2 byte)
    ext_b_mappings = {} # uc_val > 0xFFFF -> mb int representation
    four_byte_list = [] # for GB18030 ranges
    expansions = {}     # tuple(bytes) -> (cp1, cp2) for 1 MB -> 2 codepoints
    in_charmap = False

    with open(filename, 'r', encoding='utf-8', errors='ignore') as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith('#'): 
                continue
            if line == "CHARMAP":
                in_charmap = True
                continue
            if line == "END CHARMAP":
                break
            
            if in_charmap and line.startswith('<U'):
                parts = line.split()
                # Collect every <U...> tag before the byte sequence; a mapping
                # may have more than one codepoint (e.g. <U00CA><U0304>).
                cps = []
                idx = 0
                while idx < len(parts) and parts[idx].startswith('<U'):
                    cps.extend(int(m, 16) for m in re.findall(r'<U([0-9A-Fa-f]+)>', parts[idx]))
                    idx += 1
                if not cps or idx >= len(parts):
                    continue

                # Parse MultiByte hex notation sequence (\x81\x30\x81\x30)
                mb_str = parts[idx]
                mb_bytes = tuple(int(b, 16) for b in mb_str.split('\\x') if b)
                if not mb_bytes:
                    continue

                # Parse ICU Precision state indicator (|0, |1, |2, |3)
                indicator = 0
                if idx + 1 < len(parts) and parts[idx + 1].startswith('|'):
                    indicator = int(parts[idx + 1][1])

                if len(cps) > 1:
                    if len(cps) != 2 or len(mb_bytes) != 2 or any(c > 0xFFFF for c in cps):
                        print("%s: unsupported multi-codepoint mapping (need 2 MB bytes and 2 BMP codepoints): %r"
                              % (filename, line.strip()), file=sys.stderr)
                        sys.exit(1)
                    if indicator != 0:
                        print("%s: multi-codepoint mappings must be roundtrip |0 rows: %r"
                              % (filename, line.strip()), file=sys.stderr)
                        sys.exit(1)
                    expansions[mb_bytes] = (cps[0], cps[1])
                    mb_map[mb_bytes] = 0  # keep the lead/trail structure, value comes from the expansion
                    continue

                uc_val = cps[0]

                # Route to decoding structures (Roundtrip |0 or Fallback Decode |3)
                if indicator in (0, 3):
                    if len(mb_bytes) == 1:
                        sbcs_map[mb_bytes[0]] = uc_val
                    elif len(mb_bytes) >= 2:
                        if len(mb_bytes) == 4 and is_gb18030:
                            b1, b2, b3, b4 = mb_bytes
                            # Compute the linear address coordinate space specified by GB18030
                            idx = (b1 - 0x81) * 12600 + (b2 - 0x30) * 1260 + (b3 - 0x81) * 10 + (b4 - 0x30)
                            four_byte_list.append((idx, uc_val))
                        else:
                            mb_map[mb_bytes] = uc_val

                # Route to encoding structures (Roundtrip |0 or Fallback Encode |1)
                if indicator in (0, 1):
                    if len(mb_bytes) <= 2:
                        val = mb_bytes[0] if len(mb_bytes) == 1 else (mb_bytes[0] << 8) | mb_bytes[1]

                        if uc_val <= 0xFFFF:
                            wc2mb[uc_val] = val
                        else:
                            # Captures Plane 2 / HKSCS Extension B mappings seamlessly
                            ext_b_mappings[uc_val] = val

    # Collapse sequential 4-byte mappings dynamically into continuous linear calculation equations
    gb_ranges = []
    if four_byte_list:
        four_byte_list.sort(key=lambda x: x[0])
        start_idx, start_uc = four_byte_list[0]
        curr_idx, curr_uc = start_idx, start_uc
        
        for idx, uc in four_byte_list[1:]:
            if idx == curr_idx + 1 and uc == curr_uc + 1:
                curr_idx, curr_uc = idx, uc
            else:
                gb_ranges.append((start_idx, curr_idx, start_uc))
                start_idx, start_uc = idx, uc
                curr_idx, curr_uc = idx, uc
        gb_ranges.append((start_idx, curr_idx, start_uc))

    return sbcs_map, mb_map, wc2mb, gb_ranges, ext_b_mappings, expansions

def build_blob(ucm_path, cp_num, style, defchar):
    is_ebcdic = (style == "-ebcdic")
    is_gb18030 = (style == "-gb18030")
    
    sbcs_map, mb_map, wc2mb, gb_ranges, ext_b_mappings, expansions = parse_ucm(ucm_path, is_gb18030)

    if expansions and (is_gb18030 or is_ebcdic):
        print("%s: multi-codepoint mappings are only supported for stateless tables"
              % ucm_path, file=sys.stderr)
        sys.exit(1)

    if is_gb18030: magic = b'GB18'
    elif is_ebcdic: magic = f"C{cp_num:03d}".encode('ascii')[:4]
    elif expansions: magic = b'CPB2'
    else: magic = b'CPBL'

    base_header_size = 48 if expansions else 40
    sbcs_table = [0] * 256
    dbcs_lead_table = [0] * 256
    trail_windows = []
    trail_pool = []
    
    # Critical Fix: Detect if any multi-byte sequences map outside the BMP plane
    has_ext_b_in_dbcs = any(uc > 0xFFFF for uc in mb_map.values())
    is_32bit_pool = 1 if has_ext_b_in_dbcs else 0
    pool_stride = 4 if is_32bit_pool else 2

    # Populate SBCS Table
    for i in range(256):
        sbcs_table[i] = sbcs_map.get(i, 0x0000)

    # Group multi-byte mappings by lead byte (b1)
    lead_groups = {}
    for mb_bytes, uc in mb_map.items():
        b1 = mb_bytes[0]
        if b1 not in lead_groups:
            lead_groups[b1] = []
        lead_groups[b1].append((mb_bytes[1:], uc))

    # Helper function: Recursively builds intermediate & leaf trail windows (Trie)
    def compile_level_into_slot(suffix_list, slot_idx):
        current_bytes = set(s[0][0] for s in suffix_list)
        min_trail = min(current_bytes)
        max_trail = max(current_bytes)
        range_len = max_trail - min_trail + 1
        
        is_leaf = (len(suffix_list[0][0]) == 1)

        if is_leaf:
            pool_start_idx = len(trail_pool)
            trail_pool.extend([0] * range_len)
            
            for remaining, uc in suffix_list:
                b_trail = remaining[0]
                trail_pool[pool_start_idx + (b_trail - min_trail)] = uc
            
            # Action Type = 0 (Leaf Node)
            trail_windows[slot_idx] = struct.pack('<BBHI', min_trail, max_trail, 0, pool_start_idx)
        else:
            by_byte = {}
            for remaining, uc in suffix_list:
                b_curr = remaining[0]
                if b_curr not in by_byte:
                    by_byte[b_curr] = []
                by_byte[b_curr].append((remaining[1:], uc))

            base_child_idx = len(trail_windows)
            dummy_win = b'\x00' * 8
            for _ in range(range_len):
                trail_windows.append(dummy_win)

            # Action Type = 2 (Intermediate Node; pool_offset points to child window index)
            trail_windows[slot_idx] = struct.pack('<BBHI', min_trail, max_trail, 2, base_child_idx)

            for b_curr, sub_suffixes in by_byte.items():
                child_slot = base_child_idx + (b_curr - min_trail)
                compile_level_into_slot(sub_suffixes, child_slot)

    if is_ebcdic:
        for i in range(256): dbcs_lead_table[i] = 0xFFFF
        active_first_bytes = sorted(list(lead_groups.keys()))
        for idx, fb in enumerate(active_first_bytes):
            dbcs_lead_table[fb] = idx
            v_trails = [s[0][0] for s in lead_groups[fb]]
            min_t, max_t = min(v_trails), max(v_trails)
            pool_offset = len(trail_pool)
            trail_windows.append(struct.pack('<BBHI', min_t, max_t, 0, pool_offset))
            for t in range(min_t, max_t + 1):
                uc = next((s[1] for s in lead_groups[fb] if s[0][0] == t), 0x0000)
                trail_pool.append(uc)
    else:
        for b1 in range(256):
            if b1 in lead_groups:
                root_slot = len(trail_windows)
                trail_windows.append(b'\x00' * 8)
                dbcs_lead_table[b1] = 0x8000 | root_slot
                compile_level_into_slot(lead_groups[b1], root_slot)
            elif is_gb18030 and 0x81 <= b1 <= 0xFE:
                dbcs_lead_table[b1] = 0x8000

    # WC2MB Page Tables construction
    pages = [[0] * 256 for _ in range(256)]
    for uc, cp in wc2mb.items(): pages[uc >> 8][uc & 0xFF] = cp
    unique_pages, page_directory = [], []
    for p in pages:
        if p not in unique_pages: unique_pages.append(p)
        page_directory.append(unique_pages.index(p))

    # Calculate Header Offsets (SBCS table 512B + Lead table 512B)
    off_windows = base_header_size + 512 + 512
    off_pool = off_windows + (len(trail_windows) * 8)
    off_dir = off_pool + (len(trail_pool) * pool_stride)
    off_pages = off_dir + (len(page_directory) * 2)
    off_extra = off_pages + (len(unique_pages) * 512)
    extra_count = len(gb_ranges) if is_gb18030 else len(ext_b_mappings)
    extra_entry_size = 12 if is_gb18030 else 8
    off_expansions = off_extra + extra_count * extra_entry_size

    blob = bytearray()
    # Header format: magic, cp, windows, pool, dir, pages, extra, count, is_32bit_pool, defchar
    if expansions:
        blob.extend(struct.pack('<4s' + 'I' * 11, magic, cp_num, off_windows, off_pool, off_dir,
                                off_pages, off_extra, extra_count, is_32bit_pool, defchar,
                                off_expansions, len(expansions)))
    else:
        blob.extend(struct.pack('<4s' + 'I' * 9, magic, cp_num, off_windows, off_pool, off_dir,
                                off_pages, off_extra, extra_count, is_32bit_pool, defchar))
    
    # Payload sections
    for val in sbcs_table: blob.extend(struct.pack('<H', val))
    for val in dbcs_lead_table: blob.extend(struct.pack('<H', val))
    for win in trail_windows: blob.extend(win)
    
    # Write using 32-bit or 16-bit format dynamically
    for val in trail_pool: 
        blob.extend(struct.pack('<I' if is_32bit_pool else '<H', val))
        
    for idx in page_directory: blob.extend(struct.pack('<H', idx))
    for p in unique_pages:
        for val in p: blob.extend(struct.pack('<H', val))
        
    if is_gb18030:
        for start_i, end_i, start_uc in gb_ranges:
            blob.extend(struct.pack('<III', start_i, end_i, start_uc))
    else:
        sorted_ext_b = sorted(ext_b_mappings.items(), key=lambda x: x[0])
        for uni, dbcs in sorted_ext_b:
            blob.extend(struct.pack('<IHH', uni, dbcs, 0))

    # 'CPB2' expansion entries: 2-byte MB -> two BMP codepoints.
    for mb, cps in sorted(expansions.items()):
        blob.extend(struct.pack('<HHHH', (mb[0] << 8) | mb[1], cps[0], cps[1], 0))

    return blob

def main():
    if len(sys.argv) < 7:
        print("ICU UCM to CPBL Code Page Converter Tool")
        print("Usage: python build_cpbl_ucm.py <ucm_file> <output_file> -style [-bin|-c] <cp_id> <def_char> [-raw]")
        print("Styles:  -stateless  (Shift-JIS, Big5, EUC-JP, EUC-TW, etc.)")
        print("         -ebcdic     (IBM EBCDIC variants)")
        print("         -gb18030    (GB18030 range-compressed configuration)")
        print("  -bin writes the packed blob (LZ0); add -raw for the plain blob, -c for a C array.")
        sys.exit(1)
    
    ucm_file, out_file, style, out_flag, cp_id, def_char = sys.argv[1], sys.argv[2], sys.argv[3].lower(), sys.argv[4].lower(), int(sys.argv[5]), int(sys.argv[6], 0)
    
    print(f"Reading and analyzing {ucm_file}...")
    blob = bytes(build_blob(ucm_file, cp_id, style, def_char))
    
    if out_flag == "-c":
        with open(out_file, 'w', encoding='ascii') as f:
            f.write(f"/* Auto-generated from {ucm_file} */\n")
            f.write(f"const unsigned char cp{cp_id}_blob_data[{len(blob)}] = {{\n    ")
            for i, b in enumerate(blob):
                f.write(f"0x{b:02X}")
                if i < len(blob) - 1: f.write(", ")
                if (i + 1) % 12 == 0: f.write("\n    ")
            f.write("\n};\n")
        print(f"Successfully generated C header file array: {out_file} ({len(blob)} bytes)")
    else:
        raw = lz0_enc.raw_requested(sys.argv[7:])
        if not raw:
            blob, info = lz0_enc.pack_blob(blob)
            print(f"packed {out_file}: {info['raw_size']} -> {len(blob)} bytes "
                  f"({100.0 * len(blob) / info['raw_size']:.1f}%, stride {info['stride']})")
        with open(out_file, 'wb') as f: 
            f.write(blob)
        print(f"Successfully generated {'raw' if raw else 'packed'} binary file asset: {out_file} ({len(blob)} bytes)")

if __name__ == '__main__': 
    main()
