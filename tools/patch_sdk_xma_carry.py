import sys
src,dst=sys.argv[1],sys.argv[2]
raw=open(src,'rb').read().decode('utf-8'); crlf='\r\n' in raw; s=raw.replace('\r\n','\n')
if 'xma_split_frame_carry' in s: print('already applied'); sys.exit(0)
def rep1(a,b,what):
    global s
    if s.count(a)!=1: sys.exit('anchor not found exactly once: %s (%d)'%(what,s.count(a)))
    s=s.replace(a,b)
# decode block, reused verbatim for the frame that is finished from the kept part
i0=s.index('  xma_frame_.fill(0);\n'); i1=s.index('  // Compute where to go next.\n')
assert s.count('  xma_frame_.fill(0);\n')==1 and i0<i1
decode=''.join('    '+l if l.strip() else l for l in s[i0:i1].rstrip('\n').splitlines(True))+'\n'

rep1('namespace rex::audio {\n', '''REXCVAR_DEFINE_BOOL(xma_split_frame_carry, true, "Audio",
                    "sws: release an input buffer whose last frame continues in a buffer the game has not supplied yet, keep the part read so far and finish the frame when that buffer arrives");

namespace rex::audio {

// sws (tools/Patch-SdkXma.ps1): the part of a frame that was cut off at the end of an input buffer, kept until the next
// buffer arrives. One slot per context id, used under the context lock.
struct SwsSplitFrame {
  std::array<uint8_t, 2048 - 4> data{};  // payload of the buffer's last packet
  uint32_t relative_offset = 0;          // bit offset of the frame inside that packet, packet header included
  uint32_t frame_size = 0;               // 0: the 15-bit frame header itself is cut
  bool pending = false;
};
static SwsSplitFrame g_sws_split[512];
static void SwsSplitNote(const char* what, uint32_t id) {
  static std::atomic<uint32_t> count{0};
  const uint32_t n = ++count;
  if (n <= 30 || (n % 2000) == 0) {
    REXAPU_INFO("XmaContext {}: split frame {} (xma_split_frame_carry, event {})", id, what, n);
  }
}
''','namespace')

rep1('''  loop_frame_output_limit_ = 0;
  loop_start_skip_pending_ = false;
}
''','''  loop_frame_output_limit_ = 0;
  loop_start_skip_pending_ = false;
  g_sws_split[id() & 511].pending = false;  // sws
}
''','ResetDecoderState')

rep1('''    if (!next_packet) {
      SwapInputBuffer(data);
      return;
    }
''','''    if (!next_packet) {
      if (REXCVAR_GET(xma_split_frame_carry)) {
        // sws: keep the cut frame header; the buffer is released either way.
        SwsSplitFrame& sws_split = g_sws_split[id() & 511];
        std::memcpy(sws_split.data.data(), packet + kBytesPerPacketHeader, kBytesPerPacketData);
        sws_split.relative_offset = relative_offset;
        sws_split.frame_size = 0;
        sws_split.pending = true;
      }
      SwapInputBuffer(data);
      return;
    }
''','header split')

rep1('''      if (!next_packet) {
        data->error_status = 4;
        return;
      }
''','''      if (!next_packet) {
        if (REXCVAR_GET(xma_split_frame_carry)) {
          // sws: the hardware releases an exhausted buffer even in the middle of a frame; the game waits for exactly
          // that before it reuses the memory and supplies the next part of a stream. Keep what was read and let go.
          SwsSplitFrame& sws_split = g_sws_split[id() & 511];
          std::memcpy(sws_split.data.data(), packet + kBytesPerPacketHeader, kBytesPerPacketData);
          sws_split.relative_offset = relative_offset;
          sws_split.frame_size = packet_info.current_frame_size_;
          sws_split.pending = true;
          SwsSplitNote("kept, buffer released", id());
          SwapInputBuffer(data);
          return;
        }
        data->error_status = 4;
        return;
      }
''','body split')

rep1('''  if (data->input_buffer_read_offset < kBitsPerPacketHeader) {
    data->input_buffer_read_offset = kBitsPerPacketHeader;
  }

  const uint32_t current_input_size = GetCurrentInputBufferSize(data);
''','''  // sws: finish the frame that was cut off at the end of the previous input buffer (xma_split_frame_carry).
  if (g_sws_split[id() & 511].pending) {
    SwsSplitFrame& sws_split = g_sws_split[id() & 511];
    sws_split.pending = false;
    const uint32_t sws_first = xma::GetPacketFrameOffset(current_input_buffer);
    const uint32_t sws_avail = kBitsPerPacket - sws_split.relative_offset;  // bits of the frame in the kept packet
    std::memcpy(input_buffer_.data(), sws_split.data.data(), kBytesPerPacketData);
    std::memcpy(input_buffer_.data() + kBytesPerPacketData, current_input_buffer + kBytesPerPacketHeader,
                kBytesPerPacketData);
    kPacketInfo packet_info;
    BitStream stream(input_buffer_.data(), (kBitsPerPacket - kBitsPerPacketHeader) * 2);
    stream.SetOffset(sws_split.relative_offset - kBitsPerPacketHeader);
    packet_info.current_frame_size_ = sws_split.frame_size
                                          ? sws_split.frame_size
                                          : static_cast<uint32_t>(stream.Peek(kBitsPerFrameHeader));
    // Only if this buffer really continues that frame: it starts at the beginning, and its first new frame begins
    // exactly where the rest of the kept frame ends. Anything else is a new stream on this context.
    const bool sws_continues =
        data->input_buffer_read_offset <= kBitsPerPacketHeader && !is_loop_end_frame &&
        packet_info.current_frame_size_ != xma::kMaxFrameLength && packet_info.current_frame_size_ > sws_avail &&
        sws_first <= kMaxFrameSizeinBits &&
        sws_first == kBitsPerPacketHeader + (packet_info.current_frame_size_ - sws_avail);
    if (sws_continues) {
'''+decode+'''      data->input_buffer_read_offset = sws_first;
      SwsSplitNote("finished from the next buffer", id());
      return;
    }
    SwsSplitNote("dropped: the next buffer does not continue it", id());
    input_buffer_.fill(0);
  }

  if (data->input_buffer_read_offset < kBitsPerPacketHeader) {
    data->input_buffer_read_offset = kBitsPerPacketHeader;
  }

  const uint32_t current_input_size = GetCurrentInputBufferSize(data);
''','resume')
if '#include <array>' not in s: rep1('#include <algorithm>\n','#include <algorithm>\n#include <array>\n','array include')
open(dst,'wb').write((s.replace('\n','\r\n') if crlf else s).encode('utf-8'))
print('applied')
