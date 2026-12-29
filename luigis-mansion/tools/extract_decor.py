#!/usr/bin/env python3
"""Extract real Luigi's Mansion Boo 3D model, Baroque frame textures, and haunted paintings
from the user's extracted disc (disc/files/model/*.szp) into build/gen/decor_assets.h.

No game assets are committed to git; everything is generated at build time from disc/.
"""
import math, os, struct, sys

def decompress_yay0(data):
    if data[:4] != b"Yay0":
        return data
    size, link_off, chunk_off = struct.unpack(">III", data[4:16])
    out = bytearray(size)
    mask_pos = 16; link_pos = link_off; chunk_pos = chunk_off
    dst = 0; mask_bits = 0; mask = 0
    while dst < size:
        if mask_bits == 0:
            mask = struct.unpack(">I", data[mask_pos:mask_pos+4])[0]
            mask_pos += 4; mask_bits = 32
        if mask & 0x80000000:
            out[dst] = data[chunk_pos]; dst += 1; chunk_pos += 1
        else:
            b1, b2 = data[link_pos], data[link_pos+1]; link_pos += 2
            dist = ((b1 & 0x0f) << 8) | b2
            n = b1 >> 4
            if n == 0: n = data[chunk_pos] + 0x12; chunk_pos += 1
            else: n += 2
            for _ in range(n):
                out[dst] = out[dst - dist - 1]; dst += 1
        mask = (mask << 1) & 0xffffffff
        mask_bits -= 1
    return bytes(out)

def get_rarc_file(szp_path, target):
    raw = decompress_yay0(open(szp_path, "rb").read())
    assert raw[:4] == b"RARC", f"not RARC: {szp_path}"
    data_off = struct.unpack(">I", raw[12:16])[0] + 0x20
    num_nodes, node_off, num_files, file_off, str_size, str_off = struct.unpack(">IIIIII", raw[0x20:0x38])
    file_off += 0x20; str_off += 0x20
    for i in range(num_files):
        off = file_off + i * 20
        fid, nhash, flags_noff, foff, fsize = struct.unpack(">HHIII", raw[off:off+16])
        noff = flags_noff & 0xffffff
        end = raw.index(b"\x00", str_off + noff)
        name = raw[str_off+noff:end].decode("ascii", "replace")
        if name == target:
            return raw[data_off+foff:data_off+foff+fsize]
    raise FileNotFoundError(f"{target} not in {szp_path}")

def rgb565_to_rgba(v):
    r = ((v >> 11) & 31) * 255 // 31
    g = ((v >> 5) & 63) * 255 // 63
    b = (v & 31) * 255 // 31
    return (r, g, b, 255)

def decode_gx_tex(d, tex_hdr_off):
    fmt, pad, w, h = struct.unpack(">BBHH", d[tex_hdr_off:tex_hdr_off+6])
    px = bytearray(w * h * 4)
    src = tex_hdr_off + 0x20
    if fmt == 10:  # CMPR (DXT1, 8x8 macro-blocks of four 4x4 sub-blocks)
        for by in range(0, h, 8):
            for bx in range(0, w, 8):
                for sy in (0, 4):
                    for sx in (0, 4):
                        c0, c1, bits = struct.unpack(">HHI", d[src:src+8])
                        src += 8
                        r0, g0, b0, _ = rgb565_to_rgba(c0)
                        r1, g1, b1, _ = rgb565_to_rgba(c1)
                        if c0 > c1:
                            pal = [
                                (r0, g0, b0, 255),
                                (r1, g1, b1, 255),
                                ((2*r0 + r1) // 3, (2*g0 + g1) // 3, (2*b0 + b1) // 3, 255),
                                ((r0 + 2*r1) // 3, (g0 + 2*g1) // 3, (b0 + 2*b1) // 3, 255),
                            ]
                        else:
                            pal = [
                                (r0, g0, b0, 255),
                                (r1, g1, b1, 255),
                                ((r0 + r1) // 2, (g0 + g1) // 2, (b0 + b1) // 2, 255),
                                (0, 0, 0, 0),
                            ]
                        for py in range(4):
                            for px_i in range(4):
                                idx = (bits >> (30 - 2 * (py * 4 + px_i))) & 3
                                x = bx + sx + px_i
                                y = by + sy + py
                                if x < w and y < h:
                                    o = (y * w + x) * 4
                                    px[o:o+4] = bytes(pal[idx])
    elif fmt == 7:  # RGB565 (4x4 tiles)
        for by in range(0, h, 4):
            for bx in range(0, w, 4):
                for py in range(4):
                    for px_i in range(4):
                        v = struct.unpack(">H", d[src:src+2])[0]
                        src += 2
                        x = bx + px_i; y = by + py
                        if x < w and y < h:
                            o = (y * w + x) * 4
                            px[o:o+4] = bytes(rgb565_to_rgba(v))
    elif fmt == 8:  # RGB5A3 (4x4 tiles)
        for by in range(0, h, 4):
            for bx in range(0, w, 4):
                for py in range(4):
                    for px_i in range(4):
                        v = struct.unpack(">H", d[src:src+2])[0]
                        src += 2
                        if v & 0x8000:
                            r = ((v >> 10) & 31) * 255 // 31
                            g = ((v >> 5) & 31) * 255 // 31
                            b = (v & 31) * 255 // 31
                            a = 255
                        else:
                            a = ((v >> 12) & 7) * 255 // 7
                            r = ((v >> 8) & 15) * 17
                            g = ((v >> 4) & 15) * 17
                            b = (v & 15) * 17
                        x = bx + px_i; y = by + py
                        if x < w and y < h:
                            o = (y * w + x) * 4
                            px[o:o+4] = bytes((r, g, b, a))
    else:
        raise ValueError(f"Unsupported LM MDL texture format {fmt}")
    return w, h, bytes(px)

def resize_rgba(w, h, px, nw, nh):
    out = bytearray(nw * nh * 4)
    for y in range(nh):
        sy = min(h - 1, int(y * h / nh))
        for x in range(nw):
            sx = min(w - 1, int(x * w / nw))
            so = (sy * w + sx) * 4
            do = (y * nw + x) * 4
            out[do:do+4] = px[so:so+4]
    return bytes(out)

def blit_rgba(atlas, aw, ah, dx, dy, w, h, px):
    for y in range(h):
        if dy + y >= ah: break
        row = px[y*w*4:(y+1)*w*4]
        off = ((dy + y) * aw + dx) * 4
        atlas[off:off+w*4] = row

def mat4_mul(a, b):
    r = [[0.0]*4 for _ in range(4)]
    for i in range(4):
        for j in range(4):
            r[i][j] = sum(a[i][k] * b[k][j] for k in range(4))
    return r

def mat4_tr(m, v):
    return (
        m[0][0]*v[0] + m[0][1]*v[1] + m[0][2]*v[2] + m[0][3],
        m[1][0]*v[0] + m[1][1]*v[1] + m[1][2]*v[2] + m[1][3],
        m[2][0]*v[0] + m[2][1]*v[1] + m[2][2]*v[2] + m[2][3],
    )

def mat4_trn(m, v):
    x = m[0][0]*v[0] + m[0][1]*v[1] + m[0][2]*v[2]
    y = m[1][0]*v[0] + m[1][1]*v[1] + m[1][2]*v[2]
    z = m[2][0]*v[0] + m[2][1]*v[1] + m[2][2]*v[2]
    l = math.sqrt(x*x + y*y + z*z)
    return (x/l, y/l, z/l) if l > 1e-6 else (0.0, 0.0, 1.0)

def parse_mdl_mesh(d, tex_rects, aw, ah):
    """Parse Luigi's Mansion .mdl into rest-pose triangles (pos, nrm, atlas_uv)."""
    node_cnt, pkt_cnt, wt_cnt, jnt_cnt, pos_cnt, nrm_cnt, col_cnt, uv_cnt = struct.unpack(">8H", d[0x08:0x18])
    mat_cnt, de_cnt = struct.unpack(">HH", d[0x24:0x28])
    shp_cnt = struct.unpack(">H", d[0x2a:0x2c])[0]
    node_off = struct.unpack(">I", d[0x30:0x34])[0]
    pkt_off  = struct.unpack(">I", d[0x34:0x38])[0]
    jnt_off  = struct.unpack(">I", d[0x38:0x3c])[0]
    wt_off   = struct.unpack(">I", d[0x3c:0x40])[0]
    wtc_off  = struct.unpack(">I", d[0x40:0x44])[0]
    wti_off  = struct.unpack(">I", d[0x44:0x48])[0]
    pos_off  = struct.unpack(">I", d[0x48:0x4c])[0]
    nrm_off  = struct.unpack(">I", d[0x4c:0x50])[0]
    uv_off   = struct.unpack(">I", d[0x50:0x54])[0]
    mat_off  = struct.unpack(">I", d[0x68:0x6c])[0]
    smp_off  = struct.unpack(">I", d[0x6c:0x70])[0]
    shp_off  = struct.unpack(">I", d[0x70:0x74])[0]
    de_off   = struct.unpack(">I", d[0x74:0x78])[0]

    positions = [struct.unpack(">3f", d[pos_off+i*12:pos_off+i*12+12]) for i in range(pos_cnt)]
    normals   = [struct.unpack(">3f", d[nrm_off+i*12:nrm_off+i*12+12]) for i in range(nrm_cnt)]
    uvs       = [struct.unpack(">2f", d[uv_off+i*8:uv_off+i*8+8]) for i in range(uv_cnt)]

    # Joints: 3x4 row-major inverse/local matrices (48 bytes each)
    joints = []
    for i in range(jnt_cnt):
        vals = struct.unpack(">12f", d[jnt_off+i*48:jnt_off+i*48+48])
        joints.append([
            [vals[0], vals[1], vals[2], vals[3]],
            [vals[4], vals[5], vals[6], vals[7]],
            [vals[8], vals[9], vals[10], vals[11]],
            [0.0, 0.0, 0.0, 1.0],
        ])

    # Material -> sampler (+0x22 in each 0x120-byte material) -> texture index
    msz = (smp_off - mat_off) // max(1, mat_cnt)
    smp_tex = []
    for i in range(mat_cnt):
        si = struct.unpack(">h", d[mat_off + i * msz + 0x22 : mat_off + i * msz + 0x24])[0]
        if si < 0 or si >= mat_cnt: si = i
        ti = struct.unpack(">h", d[smp_off + si * 8 : smp_off + si * 8 + 2])[0]
        smp_tex.append(ti if ti >= 0 else 0)

    # Shapes: 8 bytes each (nrm_flag, pad, unk, pkt_cnt, pkt_start)
    shapes = [struct.unpack(">BBHHH", d[shp_off+i*8:shp_off+i*8+8]) for i in range(shp_cnt)]
    # Draw elements: 4 bytes each (mat_idx, shape_idx)
    draw_elems = [struct.unpack(">HH", d[de_off+i*4:de_off+i*4+4]) for i in range(de_cnt)]
    # Packets: 0x20 bytes each
    packets = []
    for i in range(pkt_cnt):
        p = d[pkt_off+i*0x20:pkt_off+i*0x20+0x20]
        dl_off, dl_sz, unk, mcnt = struct.unpack(">IIHH", p[:12])
        mtx = struct.unpack(">10H", p[12:32])
        packets.append((dl_off, dl_sz, mcnt, mtx))

    # Build node hierarchy world matrices (rest pose)
    # Scene graph nodes: 0x10 bytes each (idx, child, sibling, pad_idx, shape_cnt, shape_start, ...)
    # For Boo rest pose, positions in telesa.mdl are already in model-local space for rigid joints!
    # Let's check min/max of raw positions directly.
    tris = []
    for mat_idx, shp_idx in draw_elems:
        if shp_idx >= len(shapes): continue
        nrm_flag, _, _, pcnt, pstart = shapes[shp_idx]
        ti = smp_tex[mat_idx] if mat_idx < len(smp_tex) else 0
        rx, ry, rw, rh = tex_rects[ti]
        for pi in range(pstart, pstart + pcnt):
            dl_off, dl_sz, mcnt, mtx = packets[pi]
            cur = dl_off
            end = dl_off + dl_sz
            while cur < end:
                op = d[cur]; cur += 1
                if op == 0: break
                prim = op & 0xf8
                if prim not in (0x90, 0x98, 0xa0):
                    break
                vcount = struct.unpack(">H", d[cur:cur+2])[0]; cur += 2
                verts = []
                for _ in range(vcount):
                    pm, tm0, tm1 = d[cur], d[cur+1], d[cur+2]; cur += 3
                    p_i, n_i, u_i = struct.unpack(">HHH", d[cur:cur+6]); cur += 6
                    pos = positions[p_i] if p_i < len(positions) else (0.0, 0.0, 0.0)
                    nrm = normals[n_i] if n_i < len(normals) else (0.0, 0.0, 1.0)
                    u, v = uvs[u_i] if u_i < len(uvs) else (0.5, 0.5)
                    # Wrap UV into [0,1] and map into atlas rect (with half-texel inset)
                    u = u - math.floor(u)
                    v = v - math.floor(v)
                    au = (rx + 0.5 + u * (rw - 1.0)) / aw
                    av = (ry + 0.5 + v * (rh - 1.0)) / ah
                    verts.append((pos, nrm, (au, av), ti))
                if prim == 0x90:  # TRIANGLES
                    for k in range(0, len(verts) - 2, 3):
                        tris.append((verts[k], verts[k+1], verts[k+2]))
                elif prim == 0x98:  # TRIANGLE_STRIP
                    for k in range(len(verts) - 2):
                        if k & 1: tris.append((verts[k+1], verts[k], verts[k+2]))
                        else:     tris.append((verts[k], verts[k+1], verts[k+2]))
                elif prim == 0xa0:  # TRIANGLE_FAN
                    for k in range(1, len(verts) - 1):
                        tris.append((verts[0], verts[k], verts[k+1]))
    return tris

def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    m_dir = os.path.join(root, "disc", "files", "model")
    out_h = os.path.join(root, "build", "gen", "decor_assets.h")
    os.makedirs(os.path.dirname(out_h), exist_ok=True)

    AW, AH = 512, 512
    atlas = bytearray(AW * AH * 4)

    # 1. Decode telesa.mdl (Boo) textures -> top-left of atlas
    telesa_d = get_rarc_file(os.path.join(m_dir, "telesa.szp"), "telesa.mdl")
    t_off = struct.unpack(">I", telesa_d[0x60:0x64])[0]
    t_cnt = struct.unpack(">H", telesa_d[0x20:0x22])[0]
    boo_rects = []
    # Place 64x64 face at (0, 0), and five 8x8 color swatches at (64 + i*16, 0)
    sx = 72
    for i in range(t_cnt):
        to = struct.unpack(">I", telesa_d[t_off+i*4:t_off+i*4+4])[0]
        w, h, px = decode_gx_tex(telesa_d, to)
        if w >= 32:
            rx, ry = 0, 0
            blit_rgba(atlas, AW, AH, rx, ry, w, h, px)
            boo_rects.append((rx, ry, w, h))
        else:
            rx, ry = sx, 0
            blit_rgba(atlas, AW, AH, rx, ry, w, h, px)
            boo_rects.append((rx, ry, w, h))
            sx += w + 4

    # 2. Decode marioe.mdl (Mario's Painting + authentic carved Baroque frame!)
    mario_d = get_rarc_file(os.path.join(m_dir, "marioe.szp"), "marioe.mdl")
    mt_off = struct.unpack(">I", mario_d[0x60:0x64])[0]
    mt_cnt = struct.unpack(">H", mario_d[0x20:0x22])[0]
    mario_texs = []
    for i in range(mt_cnt):
        to = struct.unpack(">I", mario_d[mt_off+i*4:mt_off+i*4+4])[0]
        mario_texs.append(decode_gx_tex(mario_d, to))

    # Place Mario frame textures at y=64..192, and Mario painting (resized 160x192) at (0, 256)
    # tex[0]: 64x64, tex[1]: 64x64, tex[2]: 128x32, tex[3]: 32x128, tex[4]: 256x298
    blit_rgba(atlas, AW, AH, 0,   64,  mario_texs[0][0], mario_texs[0][1], mario_texs[0][2])
    blit_rgba(atlas, AW, AH, 68,  64,  mario_texs[1][0], mario_texs[1][1], mario_texs[1][2])
    blit_rgba(atlas, AW, AH, 136, 64,  mario_texs[2][0], mario_texs[2][1], mario_texs[2][2])
    blit_rgba(atlas, AW, AH, 268, 64,  mario_texs[3][0], mario_texs[3][1], mario_texs[3][2])
    m_paint = resize_rgba(mario_texs[4][0], mario_texs[4][1], mario_texs[4][2], 192, 240)
    blit_rgba(atlas, AW, AH, 0, 256, 192, 240, m_paint)

    # 3. Decode oba00g1.mdl (ornate gold corner frame) + oba01g1.mdl (Neville Portrait Ghost painting!)
    oba_d = get_rarc_file(os.path.join(m_dir, "oba00g1.szp"), "oba00g1.mdl")
    ot_off = struct.unpack(">I", oba_d[0x60:0x64])[0]
    ot_cnt = struct.unpack(">H", oba_d[0x20:0x22])[0]
    oba_texs = []
    for i in range(ot_cnt):
        to = struct.unpack(">I", oba_d[ot_off+i*4:ot_off+i*4+4])[0]
        oba_texs.append(decode_gx_tex(oba_d, to))
    blit_rgba(atlas, AW, AH, 304, 64,  oba_texs[0][0], oba_texs[0][1], oba_texs[0][2])
    blit_rgba(atlas, AW, AH, 372, 64,  oba_texs[2][0], oba_texs[2][1], oba_texs[2][2])

    oba1_d = get_rarc_file(os.path.join(m_dir, "oba01g1.szp"), "oba01g1.mdl")
    o1_off = struct.unpack(">I", oba1_d[0x60:0x64])[0]
    o1_to = struct.unpack(">I", oba1_d[o1_off+4:o1_off+8])[0]
    o1_w, o1_h, o1_px = decode_gx_tex(oba1_d, o1_to)
    o_paint = resize_rgba(o1_w, o1_h, o1_px, 192, 240)
    blit_rgba(atlas, AW, AH, 200, 256, 192, 240, o_paint)

    # 4. Extract Boo 3D mesh from telesa.mdl
    tris = parse_mdl_mesh(telesa_d, boo_rects, AW, AH)
    xs = [v[0][0] for t in tris for v in t]
    ys = [v[0][1] for t in tris for v in t]
    zs = [v[0][2] for t in tris for v in t]
    cx = 0.5 * (min(xs) + max(xs))
    cy = 0.5 * (min(ys) + max(ys))
    cz = 0.5 * (min(zs) + max(zs))
    rad = max(max(xs)-min(xs), max(ys)-min(ys), max(zs)-min(zs)) * 0.5
    print(f"Boo mesh: {len(tris)} tris, center=({cx:.1f},{cy:.1f},{cz:.1f}), radius={rad:.1f}")

    # Optional preview dump
    if "--preview" in sys.argv:
        from PIL import Image
        im = Image.frombytes("RGBA", (AW, AH), bytes(atlas))
        im.save("/tmp/decor_atlas_preview.png")
        print("Saved /tmp/decor_atlas_preview.png")

    # Write build/gen/decor_assets.h
    with open(out_h, "w") as f:
        f.write("/* Auto-generated from disc/files/model/{telesa,marioe,oba00g1}.szp — do not edit */\n")
        f.write(f"#define DECOR_ATLAS_W {AW}\n#define DECOR_ATLAS_H {AH}\n")
        f.write(f"#define BOO_TRI_COUNT {len(tris)}\n")
        f.write("typedef struct { float p[3]; float n[3]; float uv[2]; } BooVert;\n")
        f.write("static const BooVert g_boo_verts[BOO_TRI_COUNT * 3] = {\n")
        for tri in tris:
            for (pos, nrm, uv, ti) in tri:
                px = (pos[0] - cx) / rad
                py = (pos[1] - cy) / rad
                pz = (pos[2] - cz) / rad
                f.write(f"  {{{{{px:.4f}f,{py:.4f}f,{pz:.4f}f}},{{{nrm[0]:.3f}f,{nrm[1]:.3f}f,{nrm[2]:.3f}f}},{{{uv[0]:.5f}f,{uv[1]:.5f}f}}}},\n")
        f.write("};\n")
        f.write("static const unsigned char g_decor_atlas[DECOR_ATLAS_W * DECOR_ATLAS_H * 4] = {\n")
        for i in range(0, len(atlas), 32):
            f.write("  " + ",".join(str(b) for b in atlas[i:i+32]) + ",\n")
        f.write("};\n")
    print(f"Wrote {out_h} ({os.path.getsize(out_h)} bytes)")

if __name__ == "__main__":
    main()
