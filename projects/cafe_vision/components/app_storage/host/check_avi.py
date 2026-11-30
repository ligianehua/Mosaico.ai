"""Independent structural check of an MJPG AVI produced by avi_writer (no third-party deps)."""
import struct
import sys

data = open(sys.argv[1], "rb").read()
assert data[:4] == b"RIFF" and data[8:12] == b"AVI ", "not an AVI"
riff_size = struct.unpack_from("<I", data, 4)[0]
assert riff_size + 8 == len(data), f"RIFF size {riff_size + 8} != file {len(data)}"
assert data[12:16] == b"LIST" and data[20:24] == b"hdrl"
hdrl_size = struct.unpack_from("<I", data, 16)[0]
movi_at = 20 + hdrl_size
assert data[movi_at:movi_at + 4] == b"LIST" and data[movi_at + 8:movi_at + 12] == b"movi", "movi not where hdrl says"
movi_size = struct.unpack_from("<I", data, movi_at + 4)[0]
avih_frames = struct.unpack_from("<I", data, 24 + 8 + 16)[0]
pos, frames = movi_at + 12, []
end = movi_at + 8 + movi_size
while pos < end:
    cc, size = data[pos:pos + 4], struct.unpack_from("<I", data, pos + 4)[0]
    assert cc == b"00dc", cc
    payload = data[pos + 8:pos + 8 + size]
    assert payload[:2] == b"\xff\xd8" and payload[-2:] == b"\xff\xd9", "frame is not a JPEG"
    frames.append((pos - (movi_at + 8), size))
    pos += 8 + size + (size & 1)
assert pos == end, "movi size mismatch"
assert data[end:end + 4] == b"idx1"
idx_count = struct.unpack_from("<I", data, end + 4)[0] // 16
assert idx_count == len(frames) == avih_frames, (idx_count, len(frames), avih_frames)
for i, (off, size) in enumerate(frames):
    cc, flags, ioff, isize = struct.unpack_from("<4sIII", data, end + 8 + i * 16)
    assert cc == b"00dc" and flags & 0x10 and ioff == off and isize == size, (i, off, ioff, size, isize)
print(f"check_avi: {len(frames)} frames, index consistent, {len(data)} bytes")
