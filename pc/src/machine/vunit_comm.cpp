// license:BSD-3-Clause
// copyright-holders:Ariane Fugmann
//
// The link between cabinets: see vunit_comm.h.
//
// From "set_linktype" down to "send_vsync" this is src/mame/midway/midvunit_comm.cpp of the MAME branch
// SailorSat/mame midvunit_comm_0277 (commit e6afa873c0, 1 August 2025), unchanged but for what MAME provides there:
//   midway_vunit_comm_device -> VunitComm; osd_printf_verbose / logerror -> vc_log (silent unless VUNITCOMM_LOG is set);
//   m_maincpu->pc() / set_input_line() and m_dsw->read() -> the callbacks of vunit_comm.h;
//   machine().side_effects_disabled() -> false; wait_recv_ready() is at the end of this file, with a time limit;
//   where a game begins to read a cabinet's packet, recv_begin() stands for the call of wait_recv_ready() (the line
//   is kept as a comment), and comm_tick() puts a received packet in a line instead of the cabinet's buffer.
// The file is made by a script from that source (tools are not kept: the source is the branch above).
// What follows the mark "the transport" is this program's own: MAME's version is a ring of TCP connections set up by
// options of MAME (each cabinet listens for one and connects to one, and passes on what is not its own).
#include "vunit_comm.h"

#include "compat/emu_compat.h"
#include "net/room.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../net/sock.h"

namespace {
const bool g_log = std::getenv("VUNITCOMM_LOG") != nullptr;
template <class... A> void vc_log(const char *format, A... a)
{
	if (g_log) std::fprintf(stderr, format, a...);
}
double now_seconds()
{
	return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
}

VunitComm::VunitComm() {}
VunitComm::~VunitComm() { stop(); }

void VunitComm::reset()
{
	m_framesync = framesync ? 0x01 : 0x00;
	m_linkid = 0;
	m_linkstate = 0;
	m_data = 0;
	m_flags = 0;
	m_intcount = 0;
	vc_log("---\n");
}

void VunitComm::set_linktype(uint8_t linktype)
{
	m_linktype = linktype;

	switch (m_linktype)
	{
		case 1:
			// Cruis'n USA
			vc_log("VUNIT_COMM: set mode 'Cruis'n USA'\n");
			for (int i = 0; i < 2; i++)
			{
				m_link_offset[i] = 0;
				m_link_length[i] = 19;
				m_link_ready[i] = 0;
				m_link_alive[i] = 0;

				m_link_buffer[i][0] = i + 1; // link id
				m_link_buffer[i][1] = 0x00;  // head.len-h
				m_link_buffer[i][2] = 0x06;  // head.len-l
				m_link_buffer[i][3] = 0xff;  // head.chk-h
				m_link_buffer[i][4] = 0xf9;  // head.chk-l
				m_link_buffer[i][5] = 0x01;  // data 1a...
				m_link_buffer[i][6] = 0x22;  // data 1b...
				m_link_buffer[i][7] = 0x00;  // data 2a...
				m_link_buffer[i][8] = 0x00;  // data 2b...
				m_link_buffer[i][9] = 0x00;  // data 3a...
				m_link_buffer[i][10] = 0x00; // data 3b...
				m_link_buffer[i][11] = 0x00; // data 4a...
				m_link_buffer[i][12] = 0x00; // data 4b...
				m_link_buffer[i][13] = 0x00; // data 5a...
				m_link_buffer[i][14] = 0xff; // data 5b...
				m_link_buffer[i][15] = 0x64; // data 6a...
				m_link_buffer[i][16] = 0x00; // data 6b...
				m_link_buffer[i][17] = 0x01; // tail
				m_link_buffer[i][18] = 0x86; // tail
			}
			break;
		case 2:
			// Cruis'n World
			vc_log("VUNIT_COMM: set mode 'Cruis'n World'\n");
			for (int i = 0; i < 4; i++)
			{
				m_link_offset[i] = 0;
				m_link_length[i] = 19;
				m_link_ready[i] = 0;
				m_link_alive[i] = 0;

				m_link_buffer[i][0] = i + 1; // link id
				m_link_buffer[i][1] = 0x00;  // head.len-h
				m_link_buffer[i][2] = 0x06;  // head.len-l
				m_link_buffer[i][3] = 0xff;  // head.chk-h
				m_link_buffer[i][4] = 0xf9;  // head.chk-l
				m_link_buffer[i][5] = 0x03;  // data 1a...
				m_link_buffer[i][6] = 0x01;  // data 1b...
				m_link_buffer[i][7] = 0x00;  // data 2a...
				m_link_buffer[i][8] = 0x00;  // data 2b...
				m_link_buffer[i][9] = 0x00;  // data 3a...
				m_link_buffer[i][10] = 0x00; // data 3b...
				m_link_buffer[i][11] = 0x00; // data 4a...
				m_link_buffer[i][12] = 0x00; // data 4b...
				m_link_buffer[i][13] = 0x00; // data 5a...
				m_link_buffer[i][14] = 0x2b; // data 5b...
				m_link_buffer[i][15] = 0x64; // data 6a...
				m_link_buffer[i][16] = 0x00; // data 6b...
				m_link_buffer[i][17] = 0x00; // tail
				m_link_buffer[i][18] = 0x93; // tail
			}
			break;
		case 3:
			// Off Road Challenge
			vc_log("VUNIT_COMM: set mode 'Off Road Challenge'\n");
			for (int i = 0; i < 4; i++)
			{
				m_link_offset[i] = 0;
				m_link_length[i] = 41;
				m_link_ready[i] = 0;
				m_link_alive[i] = 0;

				m_link_buffer[i][0] = i + 1; // link id
				m_link_buffer[i][1] = 0x00;
				m_link_buffer[i][2] = 0x00;
				m_link_buffer[i][3] = 0x00;
				m_link_buffer[i][4] = 0x08;
				m_link_buffer[i][5] = 0x00;
				m_link_buffer[i][6] = 0x00;
				m_link_buffer[i][7] = 0x00;
				m_link_buffer[i][8] = 0x00;
				m_link_buffer[i][9] = 0x00;
				m_link_buffer[i][10] = 0x00;
				m_link_buffer[i][11] = 0x00;
				m_link_buffer[i][12] = 0x00;
				m_link_buffer[i][13] = 0x00;
				m_link_buffer[i][14] = 0x00;
				m_link_buffer[i][15] = 0x00;
				m_link_buffer[i][16] = 0x00;
				m_link_buffer[i][17] = 0x00;
				m_link_buffer[i][18] = 0x00;
				m_link_buffer[i][19] = 0x00;
				m_link_buffer[i][20] = 0x00;
				m_link_buffer[i][21] = 0x00;
				m_link_buffer[i][22] = 0x00;
				m_link_buffer[i][23] = 0x00;
				m_link_buffer[i][24] = 0x00;
				m_link_buffer[i][25] = 0x00;
				m_link_buffer[i][26] = 0x00;
				m_link_buffer[i][27] = 0x00;
				m_link_buffer[i][28] = 0x00;
				m_link_buffer[i][29] = 0x00;
				m_link_buffer[i][30] = 0x00;
				m_link_buffer[i][31] = 0x00;
				m_link_buffer[i][32] = 0x00;
				m_link_buffer[i][33] = 0x00;
				m_link_buffer[i][34] = 0x00;
				m_link_buffer[i][35] = 0x00;
				m_link_buffer[i][36] = 0x00;
				m_link_buffer[i][37] = 0x00;
				m_link_buffer[i][38] = 0x00;
				m_link_buffer[i][39] = 0x00;
				m_link_buffer[i][40] = 0x08;
			}
			break;
		default:
			vc_log("VUNIT_COMM-set_linktype: unknown linktype %d\n", m_linktype);
			break;
	}
}

uint32_t VunitComm::data_r()
{
	if (false)
		return 0;

	uint32_t result;
	switch (m_linktype)
	{
		case 1:
			result = data_r_crusnusa();
			break;

		case 2:
			result = data_r_crusnwld();
			break;

		case 3:
			result = data_r_offroadc();
			break;

		default:
			result = 0;
			break;
	}

	vc_log("data_r : %08x @ %08x.\n", result, (cpu_pc ? cpu_pc() : 0u));
	return result;
}

void VunitComm::data_w(uint32_t data)
{
	switch (m_linktype)
	{
		case 1:
			data_w_crusnusa(data);
			break;

		case 2:
			data_w_crusnwld(data);
			break;

		case 3:
			data_w_offroadc(data);
			break;

		default:
			vc_log("VUNIT_COMM-data_w: unknown linktype %d\n", m_linktype);
			break;
	}

	vc_log("data_w : %08x @ %08x.\n", data, (cpu_pc ? cpu_pc() : 0u));

	m_data = data >> 16;
}

uint32_t VunitComm::flags_r()
{
	if (false)
		return 0;

	vc_log("flags_r: %08x @ %08x.\n", 0, (cpu_pc ? cpu_pc() : 0u));

	// does that even get called?
	vc_log("flags_r() got called.");
	return 0;
}

void VunitComm::flags_w(uint32_t data)
{
	switch (m_linktype)
	{
		case 1:
			flags_w_crusnusa(data);
			break;

		case 2:
			flags_w_crusnwld(data);
			break;

		case 3:
			flags_w_offroadc(data);
			break;

		default:
			vc_log("VUNIT_COMM-flags_w: unknown linktype %d\n", m_linktype);
			break;
	}

	vc_log("flags_w: %08x @ %08x.\n", data, (cpu_pc ? cpu_pc() : 0u));

	m_flags = data >> 24;
}

// ------------------------------------------------

uint32_t VunitComm::data_r_crusnusa()
{
	switch (m_linkstate)
	{
		case 0x105:
		case 0x203:
			// do NOT recv data while reading from buffer.
			break;

		case 0x103:
		case 0x205:
			// do NOT send data while writing to buffer.
			break;

		default:
			comm_tick();
			break;
	}

	uint16_t offset = 0;
	uint32_t result = 0;
	switch (m_linkstate)
	{
		case 0x100:
			// comms idle - signal slave idle
			return 0x01000000;

		case 0x101:
			// ready to send - signal slave ready to recv
			return 0x00000000;
			
		case 0x102:
			// prepare to send
			return 0x02000000;

		case 0x103:
			// end of send - prepare to recv
			set_linkstate(0x104);
			comm_tick();
			return 0x00000000;

		case 0x105:
			// recv
			offset = m_link_offset[1];
			vc_log("VUNIT_COMM: read %02x.@ %u\n", m_link_buffer[1][offset], offset);
			result = m_link_buffer[1][offset] << 16;
			if ((offset % 2))
				result |= 0x02000000;
			m_readcount++;
			if (m_readcount == 2)
			{
				m_readcount = 0;
				m_link_offset[1] += 1;
			}
			if (m_link_offset[1] >= m_link_length[1])
			{
				set_linkstate(0x106);
			}
			return result;

		case 0x106:
			set_linkstate(0x100);
			return 0x02000000;

		case 0x200:
			// comms idle
			return 0x00000000;

		case 0x201:
			// ready to receive
			return 0x04000000;

		case 0x202:
			// prep receive
			return 0x00000000;

		case 0x203:
			// recv
			offset = m_link_offset[0];
			vc_log("VUNIT_COMM: read %02x.@ %u\n", m_link_buffer[0][offset], offset);
			result = m_link_buffer[0][offset] << 16;
			if ((offset % 2))
				result |= 0x04000000;
			m_readcount++;
			if (m_readcount == 2)
			{
				m_readcount = 0;
				m_link_offset[0] += 1;
			}
			if (m_link_offset[0] >= m_link_length[0])
			{
				set_linkstate(0x204);
			}
			return result;

		case 0x204:
			set_linkstate(0x205);
			m_link_offset[1] = 1;
			m_link_length[1] = 1;
			return 0x04000000;

		case 0x205:
			set_linkstate(0x206);
			comm_tick();
			return 0x00000000;

		default:
			break;
	}
	return 0;
}

void VunitComm::data_w_crusnusa(uint32_t data)
{
	uint8_t ctrl = (data >> 24) & 0xff;
	uint8_t payload = (data >> 16) & 0xff;
	uint8_t intr = ctrl & 0x88;

	// check if comms enabled
	if (!(m_flags & 0x20))
		return;

	if (m_linkstate == 0x00)
	{
		if ((ctrl & 0xf0) == 0xc0)
		{
			m_linkid = 1;
			set_linkstate(0x100);
			vc_log("VUNIT_COMM: we are cab-1 MASTER.\n");
		}
		else if ((ctrl & 0xf0) == 0x30)
		{
			m_linkid = 2;
			set_linkstate(0x200);
			vc_log("VUNIT_COMM: we are cab-2 SLAVE.\n");
		}
	}

	if (ctrl == 0xC8)
	{
		vc_log("VUNIT_COMM: raise VSYNC.\n");
		send_vsync(1);
		m_linkstate = 0x100;
	}

	if (intr & 0x80)
	{
		cpu_irq(2, intr & 0x08 ? ASSERT_LINE : CLEAR_LINE);
	}

	uint16_t offset = 0;
	switch (m_linkstate)
	{
		case 0x100:
			// comms idle
			if (ctrl == 0xc4)
			{
				// ready to send
				set_linkstate(0x101);
			}
			break;

		case 0x101:
			// ready to send
			if (ctrl == 0xc0)
			{
				// prepare to send
				set_linkstate(0x102);
			}
			break;

		case 0x102:
			// prepare to send
			if (ctrl == 0xc0)
			{
				// send
				set_linkstate(0x103);
				m_link_offset[0] = 1;
				m_link_length[0] = 1;
			}
			break;

		case 0x103:
			// send
			offset = m_link_offset[0];
			vc_log("VUNIT_COMM: send %02x @ %u\n", payload, offset);
			m_link_buffer[0][offset] = payload;
			offset++;
			m_link_offset[0] = m_link_length[0] = offset;
			break;

		case 0x104:
			// start recv
			set_linkstate(0x105);
			m_readcount = 0;
			m_link_offset[1] = 1;
			// (MAME: "if (m_framesync && m_link_alive[1]) wait_recv_ready(1);")
				recv_begin(1);
			break;

		case 0x106:
			set_linkstate(0x100);
			break;

		case 0x200:
			if (ctrl == 0x31)
			{
				// comms idle -> ready to receive
				set_linkstate(0x201);
				if (m_intcount == 1)
				{
					cpu_irq(2, ASSERT_LINE);
					m_intcount = 0;
				}
			}
			break;

		case 0x201:
			if (ctrl == 0x30)
			{
				// ready to receive -> prep receive
				set_linkstate(0x202);
				cpu_irq(2, CLEAR_LINE);
			}
			break;

		case 0x202:
			if (ctrl == 0x32)
			{
				// prep receive -> start receive
				set_linkstate(0x203);
				m_readcount = 0;
				m_link_offset[0] = 1;
				// (MAME: "if (m_framesync && m_link_alive[0]) wait_recv_ready(0);")
					recv_begin(0);
			}
			break;

		case 0x203:
			if (ctrl == 0x30)
			{
				set_linkstate(0x204);
			}
			break;

		case 0x205:
			// send
			offset = m_link_offset[1];
			vc_log("VUNIT_COMM: send %02x @ %u\n", payload, offset);
			m_link_buffer[1][offset] = payload;
			offset++;
			m_link_offset[1] = m_link_length[1] = offset;
			break;

		case 0x206:
			if (ctrl == 0x30)
			{
				set_linkstate(0x200);
			}
			break;

		default:
			break;
	}
}

void VunitComm::flags_w_crusnusa(uint32_t data)
{
	uint8_t newflags = (data >> 24) & 0xff;
	if (newflags != m_flags)
	{
		switch (newflags)
		{
			case 0x20:
				vc_log("VUNIT_COMM: we are READING.\n");
				break;

			case 0x60:
				vc_log("VUNIT_COMM: we are WRITING.\n");
				break;
		}
	}

	if (newflags == 0x20 && m_linkstate == 0x26)
	{
		set_linkstate(0x200);
	}
}

// ------------------------------------------------

uint32_t VunitComm::data_r_crusnwld()
{
	switch (m_linkstate)
	{
		case 0x110:
		case 0x120:
		case 0x130:
		case 0x140:
		case 0x210:
		case 0x220:
		case 0x230:
		case 0x240:
		case 0x310:
		case 0x320:
		case 0x330:
		case 0x340:
		case 0x410:
		case 0x420:
		case 0x430:
		case 0x440:
			// do NOT send/recv data while accessing a buffer.
			break;

		default:
			comm_tick();
			break;
	}

	uint16_t offset = 0;
	uint32_t result = 0;
	switch (m_linkstate)
	{
		case 0x100:
			// start of communication
			return get_linkmask_crusnwld();

		case 0x101:
			// handshake
			// status is ANDed with a pattern @ 00773c+
			vc_log("VUNIT_COMM: sync-1 step-%u\n", m_readcount);
			switch (m_readcount)
			{
				case 0:
					return 0x00ff0000;

				case 1:
					return get_linkmask_crusnwld() & 0x0c000000;

				case 2:
					return get_linkmask_crusnwld() & 0x09000000;

				case 3:
					return get_linkmask_crusnwld() & 0x03000000;

				case 4:
					return get_linkmask_crusnwld() & 0x06000000;

				case 5:
					return get_linkmask_crusnwld() & 0x01000000;

				case 6:
					return get_linkmask_crusnwld() & 0x02000000;

				case 7:
					return get_linkmask_crusnwld() & 0x04000000;

				case 8:
					set_linkstate(0x102);
					return get_linkmask_crusnwld() & 0x08000000;

				default:
					return 0;
			}
			break;

		case 0x102:
			// after handshake
			return get_linkmask_crusnwld();

		case 0x110:
			// send
			m_readcount++;
			if (m_readcount == 2)
			{
				set_linkstate(0x111);
				m_readcount = 0;
				comm_tick();
				return get_linkmask_crusnwld();
			}
			return 0x00ff0000;

		case 0x111:
			// after send - prepare recv 2
			if (m_readcount > 0)
				return 0x005a0000;
			return get_linkmask_crusnwld();

		case 0x120:
			// recv 2
			offset = m_link_offset[1];
			vc_log("VUNIT_COMM: read-1.2 %02x.@ %u\n", m_link_buffer[1][offset], offset);
			result = m_link_buffer[1][offset] << 16;
			if ((offset % 2))
				result |= 0x02000000;
			m_readcount++;
			if (m_readcount == 2)
			{
				m_readcount = 0;
				m_link_offset[1] += 1;
			}
			if (m_link_offset[1] >= m_link_length[1])
			{
				set_linkstate(0x121);
			}
			return result;

		case 0x121:
			// after recv 2
			if (m_readcount > 0)
				return 0x005a0000;
			m_readcount++;
			return 0x02ff0000;

		case 0x130:
			// recv 3
			offset = m_link_offset[2];
			vc_log("VUNIT_COMM: read-1.3 %02x.@ %u\n", m_link_buffer[2][offset], offset);
			result = m_link_buffer[2][offset] << 16;
			if ((offset % 2))
				result |= 0x04000000;
			m_readcount++;
			if (m_readcount == 2)
			{
				m_readcount = 0;
				m_link_offset[2] += 1;
			}
			if (m_link_offset[2] >= m_link_length[2])
			{
				set_linkstate(0x131);
			}
			return result;

		case 0x131:
			// after recv 3
			if (m_readcount > 0)
				return 0x005a0000;
			m_readcount++;
			return 0x04ff0000;

		case 0x140:
			// recv 4
			offset = m_link_offset[3];
			vc_log("VUNIT_COMM: read-1.4 %02x.@ %u\n", m_link_buffer[3][offset], offset);
			result = m_link_buffer[3][offset] << 16;
			if ((offset % 2))
				result |= 0x08000000;
			m_readcount++;
			if (m_readcount == 2)
			{
				m_readcount = 0;
				m_link_offset[3] += 1;
			}
			if (m_link_offset[3] >= m_link_length[3])
			{
				set_linkstate(0x141);
			}
			return result;

		case 0x141:
			// after recv 4
			if (m_readcount > 0)
				return 0x00000000;
			m_readcount++;
			return 0x08ff0000;

// -----------------------------------

		case 0x200:
			// start of communication
			return 0x00ff0000;

		case 0x201:
			// handshake
			if (m_readcount % 2)
				return 0x00ff0000;
			else
				return 0x01ff0000;

		case 0x202:
			// after handshake
			// 2pl c6 0c
			// 3pl 8e 28
			// 4pl 1e c3
			switch (get_linkcount_crusnwld())
			{
				case 2:
					if (m_readcount > 1)
						return 0x010c0000;
					m_readcount++;
					return 0x00c60000;

				case 3:
					if (m_readcount > 1)
						return 0x01280000;
					m_readcount++;
					return 0x008e0000;

				case 4:
					if (m_readcount > 1)
						return 0x01c30000;
					m_readcount++;
					return 0x001e0000;

				default:
					return 0;
			}

		case 0x203:
			// prepare recv 1
			return 0x005a0000;

		case 0x210:
			// recv 1
			offset = m_link_offset[0];
			vc_log("VUNIT_COMM: read-2.1 %02x.@ %u\n", m_link_buffer[0][offset], offset);
			result = m_link_buffer[0][offset] << 16;
			if ((offset % 2))
				result |= 0x01000000;
			m_readcount++;
			if (m_readcount == 2)
			{
				m_readcount = 0;
				m_link_offset[0] += 1;
			}
			if (m_link_offset[0] >= m_link_length[0])
			{
				set_linkstate(0x211);
			}
			return result;

		case 0x211:
			// after recv 1 - before send
			if (m_readcount > 0)
				return 0x01ff0000;
			return 0x00ff0000;

		case 0x220:
			// send
			if (m_readcount > 0)
			{
				set_linkstate(0x221);
				m_readcount = 0;
				comm_tick();
				switch (get_linkcount_crusnwld())
				{
					case 2:
						return 0x01ff0000;

					case 3:
						return 0x05ff0000;

					case 4:
						return 0x0dff0000;

					default:
						return 0;
				}
			}
			m_readcount++;
			return 0x00ff0000;

		case 0x221:
			// after send - prepare recv 3
			m_readcount++;
			return 0x005a0000;

		case 0x230:
			// recv 3
			offset = m_link_offset[2];
			vc_log("VUNIT_COMM: read-2.3 %02x.@ %u\n", m_link_buffer[2][offset], offset);
			result = m_link_buffer[2][offset] << 16;
			if ((offset % 2))
				result |= 0x04000000;
			m_readcount++;
			if (m_readcount == 2)
			{
				m_readcount = 0;
				m_link_offset[2] += 1;
			}
			if (m_link_offset[2] >= m_link_length[2])
			{
				set_linkstate(0x231);
			}
			return result;

		case 0x231:
			// after recv 3 - before recv 4
			m_readcount++;
			if (m_readcount > 1)
				return 0x005a0000;
			return 0x04ff0000;

		case 0x240:
			// recv 4
			offset = m_link_offset[3];
			vc_log("VUNIT_COMM: read-2.4 %02x.@ %u\n", m_link_buffer[2][offset], offset);
			result = m_link_buffer[3][offset] << 16;
			if ((offset % 2))
				result |= 0x08000000;
			m_readcount++;
			if (m_readcount == 2)
			{
				m_readcount = 0;
				m_link_offset[3] += 1;
			}
			if (m_link_offset[3] >= m_link_length[3])
			{
				set_linkstate(0x241);
			}
			return result;

		case 0x241:
			// after recv 4
			if (m_readcount > 0)
				return 0x00000000;
			m_readcount++;
			return 0x08ff0000;

// -----------------------------------

		case 0x300:
			// start of communication
			return 0x00ff0000;

		case 0x301:
			// handshake
			if (m_readcount % 2)
				return 0x00ff0000;
			else
				return 0x01ff0000;

		case 0x302:
			// after handshake
			// 2pl c6 0c
			// 3pl 8e 28
			// 4pl 1e c3
			switch (get_linkcount_crusnwld())
			{
				case 2:
					if (m_readcount > 1)
						return 0x010c0000;
					m_readcount++;
					return 0x00c60000;

				case 3:
					if (m_readcount > 1)
						return 0x01280000;
					m_readcount++;
					return 0x008e0000;

				case 4:
					if (m_readcount > 1)
						return 0x01c30000;
					m_readcount++;
					return 0x001e0000;

				default:
					return 0;
			}

		case 0x303:
			// prepare recv 1
			return 0x005a0000;

		case 0x310:
			// recv 1
			offset = m_link_offset[0];
			vc_log("VUNIT_COMM: read-3.1 %02x.@ %u\n", m_link_buffer[0][offset], offset);
			result = m_link_buffer[0][offset] << 16;
			if ((offset % 2))
				result |= 0x01000000;
			m_readcount++;
			if (m_readcount == 2)
			{
				m_readcount = 0;
				m_link_offset[0] += 1;
			}
			if (m_link_offset[0] >= m_link_length[0])
			{
				set_linkstate(0x311);
			}
			return result;

		case 0x311:
			// after recv 1 - before recv 2
			m_readcount++;
			if (m_readcount > 1)
				return 0x005a0000;
			return 0x01ff0000;

		case 0x320:
			// recv 2
			offset = m_link_offset[1];
			vc_log("VUNIT_COMM: read-3.2 %02x.@ %u\n", m_link_buffer[1][offset], offset);
			result = m_link_buffer[1][offset] << 16;
			if ((offset % 2))
				result |= 0x02000000;
			m_readcount++;
			if (m_readcount == 2)
			{
				m_readcount = 0;
				m_link_offset[1] += 1;
			}
			if (m_link_offset[1] >= m_link_length[1])
			{
				set_linkstate(0x321);
			}
			return result;

		case 0x321:
			// after recv 2 - before send
			if (m_readcount > 0)
				return 0x02ff0000;
			return 0x00ff0000;

		case 0x330:
			// send
			if (m_readcount > 0)
			{
				set_linkstate(0x331);
				m_readcount = 0;
				comm_tick();
				switch (get_linkcount_crusnwld())
				{
					case 2:
						return 0x03ff0000;

					case 3:
						return 0x03ff0000;

					case 4:
						return 0x0bff0000;

					default:
						return 0;
				}
			}
			m_readcount++;
			return 0x00ff0000;

		case 0x331:
			// after send - prepare recv 4
			m_readcount++;
			return 0x005a0000;

		case 0x340:
			// recv 4
			offset = m_link_offset[3];
			vc_log("VUNIT_COMM: read-3.4 %02x.@ %u\n", m_link_buffer[2][offset], offset);
			result = m_link_buffer[3][offset] << 16;
			if ((offset % 2))
				result |= 0x08000000;
			m_readcount++;
			if (m_readcount == 2)
			{
				m_readcount = 0;
				m_link_offset[3] += 1;
			}
			if (m_link_offset[3] >= m_link_length[3])
			{
				set_linkstate(0x341);
			}
			return result;

		case 0x341:
			// after recv 4
			if (m_readcount > 0)
				return 0x00000000;
			m_readcount++;
			return 0x08ff0000;

// -----------------------------------

		case 0x400:
			// start of communication
			return 0x00ff0000;

		case 0x401:
			// handshake
			if (m_readcount % 2)
				return 0x00ff0000;
			else
				return 0x01ff0000;

		case 0x402:
			// after handshake
			// 2pl c6 0c
			// 3pl 8e 28
			// 4pl 1e c3
			switch (get_linkcount_crusnwld())
			{
				case 2:
					if (m_readcount > 1)
						return 0x010c0000;
					m_readcount++;
					return 0x00c60000;

				case 3:
					if (m_readcount > 1)
						return 0x01280000;
					m_readcount++;
					return 0x008e0000;

				case 4:
					if (m_readcount > 1)
						return 0x01c30000;
					m_readcount++;
					return 0x001e0000;

				default:
					return 0;
			}

		case 0x403:
			// prepare recv 1
			return 0x005a0000;

		case 0x410:
			// recv 1
			offset = m_link_offset[0];
			vc_log("VUNIT_COMM: read-4.1 %02x.@ %u\n", m_link_buffer[0][offset], offset);
			result = m_link_buffer[0][offset] << 16;
			if ((offset % 2))
				result |= 0x01000000;
			m_readcount++;
			if (m_readcount == 2)
			{
				m_readcount = 0;
				m_link_offset[0] += 1;
			}
			if (m_link_offset[0] >= m_link_length[0])
			{
				set_linkstate(0x411);
			}
			return result;

		case 0x411:
			// after recv 1 - before recv 2
			m_readcount++;
			if (m_readcount > 1)
				return 0x005a0000;
			return 0x01ff0000;

		case 0x420:
			// recv 2
			offset = m_link_offset[1];
			vc_log("VUNIT_COMM: read-4.2 %02x.@ %u\n", m_link_buffer[1][offset], offset);
			result = m_link_buffer[1][offset] << 16;
			if ((offset % 2))
				result |= 0x02000000;
			m_readcount++;
			if (m_readcount == 2)
			{
				m_readcount = 0;
				m_link_offset[1] += 1;
			}
			if (m_link_offset[1] >= m_link_length[1])
			{
				set_linkstate(0x421);
			}
			return result;

		case 0x421:
			// after recv 2 - before recv 3
			m_readcount++;
			if (m_readcount > 1)
				return 0x005a0000;
			return 0x02ff0000;

		case 0x430:
			// recv 3
			offset = m_link_offset[2];
			vc_log("VUNIT_COMM: read-4.3 %02x.@ %u\n", m_link_buffer[2][offset], offset);
			result = m_link_buffer[2][offset] << 16;
			if ((offset % 2))
				result |= 0x04000000;
			m_readcount++;
			if (m_readcount == 2)
			{
				m_readcount = 0;
				m_link_offset[2] += 1;
			}
			if (m_link_offset[2] >= m_link_length[2])
			{
				set_linkstate(0x431);
			}
			return result;

		case 0x431:
			// after recv 3 - before send
			if (m_readcount > 0)
				return 0x04ff0000;
			return 0x00ff0000;

		case 0x440:
			// send
			if (m_readcount > 0)
			{
				set_linkstate(0x441);
				m_readcount = 0;
				comm_tick();
				switch (get_linkcount_crusnwld())
				{
					case 2:
						return 0x03ff0000;

					case 3:
						return 0x07ff0000;

					case 4:
						return 0x07ff0000;

					default:
						return 0;
				}
			}
			m_readcount++;
			return 0x00ff0000;

		case 0x441:
			// after send
			return 0x00ff0000;

		default:
			return 0;
	}
}

void VunitComm::data_w_crusnwld(uint32_t data)
{
	uint8_t ctrl = (data >> 24) & 0xff;
	uint8_t payload = (data >> 16) & 0xff;

	// check if comms enabled
	if (!(m_flags & 0x20))
		return;

	if (m_linkstate == 0x00)
	{
		switch (ctrl & 0xf0)
		{
			case 0x10:
				m_linkid = 1;
				set_linkstate(0x100);
				vc_log("VUNIT_COMM: we are cab 1 - MASTER.\n");
				break;

			case 0x20:
				m_linkid = 2;
				set_linkstate(0x200);
				vc_log("VUNIT_COMM: we are cab 2 - SLAVE.\n");
				break;

			case 0x40:
				m_linkid = 3;
				set_linkstate(0x300);
				vc_log("VUNIT_COMM: we are cab 3 - SLAVE.\n");
				break;

			case 0x80:
				m_linkid = 4;
				set_linkstate(0x400);
				vc_log("VUNIT_COMM: we are cab 4 - SLAVE.\n");
				break;
		}
	}

	uint16_t offset = 0;
	switch (m_linkstate)
	{
		case 0x100:
			// start of communication
			if (ctrl == 0x11)
			{
				// handshake
				set_linkstate(0x101);
				m_readcount = 0x00;
			}
			break;

		case 0x101:
			// handshake
			m_readcount++;
			break;

		case 0x102:
			// after handshake
			if (ctrl == 0x10 && payload == 0xa5)
			{
				// handshake error
				set_linkstate(0x100);
			}
			else if (ctrl == 0x10 && payload == 0x5a)
			{
				// handshake ok
				set_linkstate(0x110);
				m_link_offset[0] = 1;
				m_link_length[0] = 1;
				m_readcount = 0x00;
			}
			break;

		case 0x110:
			// send
			offset = m_link_offset[0];
			vc_log("VUNIT_COMM: send-1 %02x @ %u\n", payload, offset);
			m_link_buffer[0][offset] = payload;
			offset++;
			m_link_offset[0] = m_link_length[0] = offset;
			break;

		case 0x111:
			// after send - prepare recv 2
			if (ctrl == 0x11)
			{
				m_readcount = 1;
			}
			else if (ctrl == 0x10)
			{
				set_linkstate(0x120);
				m_readcount = 0;
				m_link_offset[1] = 1;
				// (MAME: "if (m_framesync && m_link_alive[1]) wait_recv_ready(1);")
					recv_begin(1);
			}
			break;

		case 0x120:
			// recv 2
			if (ctrl == 0x10 && payload == 0xa5)
				set_linkstate(0x100);
			if (ctrl == 0x11)
			{
				set_linkstate(0x121);
			}
			break;

		case 0x121:
			// after recv 2 - prepare recv 3
			if (ctrl == 0x10)
			{
				if (payload == 0xa5)
					set_linkstate(0x100);
				else
				{
					set_linkstate(0x130);
					m_readcount = 0;
					m_link_offset[2] = 1;
					// (MAME: "if (m_framesync && m_link_alive[2]) wait_recv_ready(2);")
						recv_begin(2);
				}
			}
			break;

		case 0x130:
			// recv 3
			if (ctrl == 0x10 && payload == 0xa5)
				set_linkstate(0x100);
			if (ctrl == 0x11)
			{
				set_linkstate(0x131);
			}
			break;

		case 0x131:
			// after recv 3
			if (ctrl == 0x10)
			{
				if (payload == 0xa5)
					set_linkstate(0x100);
				else
				{
					set_linkstate(0x140);
					m_readcount = 0;
					m_link_offset[3] = 1;
					// (MAME: "if (m_framesync && m_link_alive[3]) wait_recv_ready(3);")
						recv_begin(3);
				}
			}
			break;

		case 0x140:
			// recv 4
			if (ctrl == 0x10 && payload == 0xa5)
				set_linkstate(0x100);
			if (ctrl == 0x11)
			{
				set_linkstate(0x141);
			}
			break;

		case 0x141:
			// after recv 4
			if (ctrl == 0x10)
				set_linkstate(0x100);
			break;

// ------------------------------------------------

		case 0x200:
			if (ctrl == 0x22)
			{
				set_linkstate(0x201);
				m_readcount = 0;
			}
			break;

		case 0x201:
			// handshake
			vc_log("VUNIT_COMM: sync-2 step-%u\n", m_readcount);
			m_readcount++;
			if (m_readcount == 9)
			{
				set_linkstate(0x202);
				m_readcount = 0;
			}
			break;

		case 0x202:
			// after handshake
			if (ctrl == 0x22)
			{
				set_linkstate(0x203);
			}
			break;

		case 0x203:
			// prepare recv 1
			if (ctrl == 0x20)
			{
				set_linkstate(0x210);
				m_readcount = 0;
				m_link_offset[0] = 1;
				// (MAME: "if (m_framesync && m_link_alive[0]) wait_recv_ready(0);")
					recv_begin(0);
			}
			break;

		case 0x210:
			// recv 1
			if (ctrl == 0x22)
			{
				set_linkstate(0x211);
				m_readcount = 0;
			}
			break;

		case 0x211:
			// after recv - before send
			if (ctrl == 0x22)
			{
				m_readcount = 1;
			}
			else if (ctrl == 0x20 && payload == 0x5a)
			{
				set_linkstate(0x220);
				m_link_offset[1] = 1;
				m_link_length[1] = 1;
				m_readcount = 0x00;
			}
			break;

		case 0x220:
			// send
			offset = m_link_offset[1];
			vc_log("VUNIT_COMM: send-2 %02x @ %u\n", payload, offset);
			m_link_buffer[1][offset] = payload;
			offset++;
			m_link_offset[1] = m_link_length[1] = offset;
			break;

		case 0x221:
			// after send - prepare recv 3
			if (ctrl == 0x20)
			{
				if (m_readcount == 2)
				{
					set_linkstate(0x230);
					m_readcount = 0;
					m_link_offset[2] = 1;
					// (MAME: "if (m_framesync && m_link_alive[2]) wait_recv_ready(2);")
						recv_begin(2);
				}
				else
				{
					set_linkstate(0x200);
				}
			}
			break;

		case 0x230:
			// recv 3
			if (ctrl == 0x22)
			{
				set_linkstate(0x231);
				m_readcount = 0;
			}
			break;

		case 0x231:
			// after recv 3 - before recv 4
			if (ctrl == 0x20)
			{
				if (m_readcount > 1)
				{
					set_linkstate(0x240);
					m_readcount = 0;
					m_link_offset[3] = 1;
					// (MAME: "if (m_framesync && m_link_alive[3]) wait_recv_ready(3);")
						recv_begin(3);
				}
				else
				{
					set_linkstate(0x200);
				}
			}
			break;

		case 0x240:
			// recv 4
			if (ctrl == 0x22)
			{
				set_linkstate(0x241);
				m_readcount = 0;
			}
			break;

		case 0x241:
			// after recv 4
			if (ctrl == 0x20)
				set_linkstate(0x200);
			break;

// ------------------------------------------------

		case 0x300:
			if (ctrl == 0x44)
			{
				set_linkstate(0x301);
				m_readcount = 0;
			}
			break;

		case 0x301:
			// handshake
			vc_log("VUNIT_COMM: sync-3 step-%u\n", m_readcount);
			m_readcount++;
			if (m_readcount == 9)
			{
				set_linkstate(0x302);
				m_readcount = 0;
			}
			break;

		case 0x302:
			// after handshake
			if (ctrl == 0x44)
			{
				set_linkstate(0x303);
			}
			break;

		case 0x303:
			// prepare recv 1
			if (ctrl == 0x40)
			{
				set_linkstate(0x310);
				m_readcount = 0;
				m_link_offset[0] = 1;
				// (MAME: "if (m_framesync && m_link_alive[0]) wait_recv_ready(0);")
					recv_begin(0);
			}
			break;

		case 0x310:
			// recv 1
			if (ctrl == 0x44)
			{
				set_linkstate(0x311);
				m_readcount = 0;
			}
			break;

		case 0x311:
			// after recv 1 - before recv 2
			if (ctrl == 0x40)
			{
				if (m_readcount > 1)
				{
					set_linkstate(0x320);
					m_readcount = 0;
					m_link_offset[1] = 1;
					// (MAME: "if (m_framesync && m_link_alive[1]) wait_recv_ready(1);")
						recv_begin(1);
				}
				else
				{
					set_linkstate(0x300);
				}
			}
			break;

		case 0x320:
			// recv 2
			if (ctrl == 0x44)
			{
				set_linkstate(0x321);
				m_readcount = 0;
			}
			break;

		case 0x321:
			// after recv 2 - before send
			if (ctrl == 0x44)
			{
				m_readcount = 1;
			}
			else if (ctrl == 0x40 && payload == 0x5a)
			{
				set_linkstate(0x330);
				m_link_offset[2] = 1;
				m_link_length[2] = 1;
				m_readcount = 0x00;
			}
			break;

		case 0x330:
			// send
			offset = m_link_offset[2];
			vc_log("VUNIT_COMM: send-3 %02x @ %u\n", payload, offset);
			m_link_buffer[2][offset] = payload;
			offset++;
			m_link_offset[2] = m_link_length[2] = offset;
			break;

		case 0x331:
			// after send - prepare recv 4
			if (ctrl == 0x40)
			{
				if (m_readcount == 2)
				{
					set_linkstate(0x340);
					m_readcount = 0;
					m_link_offset[3] = 1;
					// (MAME: "if (m_framesync && m_link_alive[3]) wait_recv_ready(3);")
						recv_begin(3);
				}
				else
				{
					set_linkstate(0x300);
				}
			}
			break;

		case 0x340:
			// recv 4
			if (ctrl == 0x44)
			{
				set_linkstate(0x341);
				m_readcount = 0;
			}
			break;

		case 0x341:
			// after recv 4
			if (ctrl == 0x40)
				set_linkstate(0x300);
			break;

// ------------------------------------------------

		case 0x400:
			if (ctrl == 0x88)
			{
				set_linkstate(0x401);
				m_readcount = 0;
			}
			break;

		case 0x401:
			// handshake
			vc_log("VUNIT_COMM: sync-4 step-%u\n", m_readcount);
			m_readcount++;
			if (m_readcount == 9)
			{
				set_linkstate(0x402);
				m_readcount = 0;
			}
			break;

		case 0x402:
			// after handshake
			if (ctrl == 0x88)
			{
				set_linkstate(0x403);
			}
			break;

		case 0x403:
			// prepare recv 1
			if (ctrl == 0x80)
			{
				set_linkstate(0x410);
				m_readcount = 0;
				m_link_offset[0] = 1;
				// (MAME: "if (m_framesync && m_link_alive[0]) wait_recv_ready(0);")
					recv_begin(0);
			}
			break;

		case 0x410:
			// recv 1
			if (ctrl == 0x88)
			{
				set_linkstate(0x411);
				m_readcount = 0;
			}
			break;

		case 0x411:
			// after recv 1 - before recv 2
			if (ctrl == 0x80)
			{
				if (m_readcount > 1)
				{
					set_linkstate(0x420);
					m_readcount = 0;
					m_link_offset[1] = 1;
					// (MAME: "if (m_framesync && m_link_alive[1]) wait_recv_ready(1);")
						recv_begin(1);
				}
				else
				{
					set_linkstate(0x400);
				}
			}
			break;

		case 0x420:
			// recv 2
			if (ctrl == 0x88)
			{
				set_linkstate(0x421);
				m_readcount = 0;
			}
			break;

		case 0x421:
			// after recv 2 - before recv 3
			if (ctrl == 0x80)
			{
				if (m_readcount > 1)
				{
					set_linkstate(0x430);
					m_readcount = 0;
					m_link_offset[2] = 1;
					// (MAME: "if (m_framesync && m_link_alive[2]) wait_recv_ready(2);")
						recv_begin(2);
				}
				else
				{
					set_linkstate(0x400);
				}
			}
			break;

		case 0x430:
			// recv 3
			if (ctrl == 0x88)
			{
				set_linkstate(0x431);
				m_readcount = 0;
			}
			break;

		case 0x431:
			// after recv 3 - before send
			if (ctrl == 0x88)
			{
				m_readcount = 1;
			}
			else if (ctrl == 0x80 && payload == 0x5a)
			{
				set_linkstate(0x440);
				m_link_offset[3] = 1;
				m_link_length[3] = 1;
				m_readcount = 0x00;
			}
			break;

		case 0x440:
			// send
			offset = m_link_offset[3];
			vc_log("VUNIT_COMM: send-4 %02x @ %u\n", payload, offset);
			m_link_buffer[3][offset] = payload;
			offset++;
			m_link_offset[3] = m_link_length[3] = offset;
			break;

		case 0x441:
			// after send
			if (ctrl == 0x80)
				set_linkstate(0x400);
			break;
		default:
			break;
	}
}

void VunitComm::flags_w_crusnwld(uint32_t data)
{
	uint8_t newflags = (data >> 24) & 0xff;
	if (newflags != m_flags)
	{
		switch (newflags)
		{
			case 0x20:
				vc_log("VUNIT_COMM: we are READING.\n");
				break;

			case 0x60:
				vc_log("VUNIT_COMM: we are WRITING.\n");
				break;
		}
	}
}

// ------------------------------------------------

uint32_t VunitComm::data_r_offroadc()
{
	if (!get_linkenabled_offroadc())
		return 0;

	switch (m_linkstate)
	{
		case 0x111:
		case 0x121:
		case 0x131:
		case 0x141:
		case 0x211:
		case 0x221:
		case 0x231:
		case 0x241:
		case 0x311:
		case 0x321:
		case 0x331:
		case 0x341:
		case 0x411:
		case 0x421:
		case 0x431:
		case 0x441:
			// do NOT send/recv data while accessing a buffer.
			break;

		default:
			comm_tick();
			break;
	}

	uint16_t offset = 0;
	uint32_t result = 0;
	switch (m_linkstate)
	{
		case 0x100:
			// start of communication
			// 2 players = 04;
			// 3 players = 06;
			// 4 players = 07;
			return 0x07000000;

		case 0x101:
			// handshake
			return 0x00000000;

		case 0x140:
			// pre recv 4
			m_readcount++;
			if (m_readcount == 2)
			{
				set_linkstate(0x141);
				m_readcount = 0;
				m_link_offset[3] = 1;
				// (MAME: "if (m_framesync && m_link_alive[3]) wait_recv_ready(3);")
					recv_begin(3);
			}
			return 0x00ff0000;

		case 0x141:
			// recv 4
			offset = m_link_offset[3];
			vc_log("VUNIT_COMM: read-1.4 %02x.@ %u\n", m_link_buffer[3][offset], offset);
			result = m_link_buffer[3][offset] << 16;
			if ((offset % 2))
				result |= 0x01000000;
			m_readcount++;
			if (m_readcount == 2)
			{
				m_readcount = 0;
				m_link_offset[3] += 1;
			}
			if (m_link_offset[3] >= m_link_length[3])
			{
				set_linkstate(0x142);
			}
			return result;

		case 0x142:
			// after recv 4
			m_readcount++;
			if (m_readcount == 2)
			{
				set_linkstate(0x130);
				m_readcount = 0;
			}
			return 0x01ff0000;

		case 0x130:
			// pre recv 3
			m_readcount++;
			if (m_readcount == 2)
			{
				set_linkstate(0x131);
				m_readcount = 0;
				m_link_offset[2] = 1;
				// (MAME: "if (m_framesync && m_link_alive[2]) wait_recv_ready(2);")
					recv_begin(2);
			}
			return 0x00ff0000;

		case 0x131:
			// recv 3
			offset = m_link_offset[2];
			vc_log("VUNIT_COMM: read-1.3 %02x.@ %u\n", m_link_buffer[2][offset], offset);
			result = m_link_buffer[2][offset] << 16;
			if ((offset % 2))
				result |= 0x01000000;
			m_readcount++;
			if (m_readcount == 2)
			{
				m_readcount = 0;
				m_link_offset[2] += 1;
			}
			if (m_link_offset[2] >= m_link_length[2])
			{
				set_linkstate(0x132);
			}
			return result;

		case 0x132:
			// after recv 3
			m_readcount++;
			if (m_readcount == 2)
			{
				set_linkstate(0x120);
				m_readcount = 0;
			}
			return 0x01ff0000;

		case 0x120:
			// pre recv 2
			m_readcount++;
			if (m_readcount == 2)
			{
				set_linkstate(0x121);
				m_readcount = 0;
				m_link_offset[1] = 1;
				// (MAME: "if (m_framesync && m_link_alive[1]) wait_recv_ready(1);")
					recv_begin(1);
			}
			return 0x00ff0000;

		case 0x121:
			// recv 2
			offset = m_link_offset[1];
			vc_log("VUNIT_COMM: read-1.2 %02x.@ %u\n", m_link_buffer[1][offset], offset);
			result = m_link_buffer[1][offset] << 16;
			if ((offset % 2))
				result |= 0x01000000;
			m_readcount++;
			if (m_readcount == 2)
			{
				m_readcount = 0;
				m_link_offset[1] += 1;
			}
			if (m_link_offset[1] >= m_link_length[1])
			{
				set_linkstate(0x122);
			}
			return result;

		case 0x122:
			// after recv 2
			m_readcount++;
			if (m_readcount == 2)
			{
				set_linkstate(0x110);
				m_readcount = 0;
			}
			return 0x01ff0000;

		case 0x110:
			// pre send 1
			return 0x00ff0000;

		case 0x150:
			return 0x07000000;

		case 0x151:
			// if 0x07000000 will send 0x80d50000
			// if 0x00000000 will send 0x802a0000
			return 0x00000000;

// ------------------------------------------------

		case 0x200:
			// comms idle
			return 0x00000000;

		case 0x201:
			// handshake 1
			return 0x00aa0000;

		case 0x202:
			// handshake 2
			return 0x005f0000;

		case 0x240:
			// pre recv 4
			m_readcount++;
			if (m_readcount == 2)
			{
				set_linkstate(0x241);
				m_readcount = 0;
				m_link_offset[3] = 1;
				// (MAME: "if (m_framesync && m_link_alive[3]) wait_recv_ready(3);")
					recv_begin(3);
			}
			return 0x00ff0000;

		case 0x241:
			// recv 4
			offset = m_link_offset[3];
			vc_log("VUNIT_COMM: read-2.4 %02x.@ %u\n", m_link_buffer[3][offset], offset);
			result = m_link_buffer[3][offset] << 16;
			if ((offset % 2))
				result |= 0x01000000;
			m_readcount++;
			if (m_readcount == 2)
			{
				m_readcount = 0;
				m_link_offset[3] += 1;
			}
			if (m_link_offset[3] >= m_link_length[3])
			{
				set_linkstate(0x242);
			}
			return result;

		case 0x242:
			// after recv 4
			m_readcount++;
			if (m_readcount == 2)
			{
				set_linkstate(0x230);
				m_readcount = 0;
			}
			return 0x01ff0000;

		case 0x230:
			// pre recv 3
			m_readcount++;
			if (m_readcount == 2)
			{
				set_linkstate(0x231);
				m_readcount = 0;
				m_link_offset[2] = 1;
				// (MAME: "if (m_framesync && m_link_alive[2]) wait_recv_ready(2);")
					recv_begin(2);
			}
			return 0x00ff0000;

		case 0x231:
			// recv 3
			offset = m_link_offset[2];
			vc_log("VUNIT_COMM: read-2.3 %02x.@ %u\n", m_link_buffer[2][offset], offset);
			result = m_link_buffer[2][offset] << 16;
			if ((offset % 2))
				result |= 0x01000000;
			m_readcount++;
			if (m_readcount == 2)
			{
				m_readcount = 0;
				m_link_offset[2] += 1;
			}
			if (m_link_offset[2] >= m_link_length[2])
			{
				set_linkstate(0x232);
			}
			return result;

		case 0x232:
			// after recv 3
			m_readcount++;
			if (m_readcount == 2)
			{
				set_linkstate(0x220);
				m_readcount = 0;
			}
			return 0x01ff0000;

		case 0x220:
			// pre send 2
			return 0x00ff0000;

		case 0x211:
			// recv 1
			offset = m_link_offset[0];
			vc_log("VUNIT_COMM: read-2.1 %02x.@ %u\n", m_link_buffer[0][offset], offset);
			result = m_link_buffer[0][offset] << 16;
			if ((offset % 2))
				result |= 0x01000000;
			m_readcount++;
			if (m_readcount == 2)
			{
				m_readcount = 0;
				m_link_offset[0] += 1;
			}
			if (m_link_offset[0] >= m_link_length[0])
			{
				set_linkstate(0x212);
			}
			return result;

		case 0x212:
			// after recv 1
			m_readcount++;
			if (m_readcount == 2)
			{
				set_linkstate(0x203);
				m_readcount = 0;
			}
			return 0x01ff0000;

		case 0x204:
			return 0x00850000;

		case 0x205:
			// if 0x002a0000 will send 0x40000000
			// if 0x00d50000 will send 0x44000000
			return 0x002a0000;

// ------------------------------------------------

		case 0x300:
			// comms idle
			return 0x00000000;

		case 0x301:
			// handshake 1
			return 0x00aa0000;

		case 0x302:
			// handshake 2
			return 0x005f0000;

		case 0x340:
			// pre recv 4
			m_readcount++;
			if (m_readcount == 2)
			{
				set_linkstate(0x341);
				m_readcount = 0;
				m_link_offset[3] = 1;
				// (MAME: "if (m_framesync && m_link_alive[3]) wait_recv_ready(3);")
					recv_begin(3);
			}
			return 0x00ff0000;

		case 0x341:
			// recv 4
			offset = m_link_offset[3];
			vc_log("VUNIT_COMM: read-3.4 %02x.@ %u\n", m_link_buffer[3][offset], offset);
			result = m_link_buffer[3][offset] << 16;
			if ((offset % 2))
				result |= 0x01000000;
			m_readcount++;
			if (m_readcount == 2)
			{
				m_readcount = 0;
				m_link_offset[3] += 1;
			}
			if (m_link_offset[3] >= m_link_length[3])
			{
				set_linkstate(0x342);
			}
			return result;

		case 0x342:
			// after recv 4
			m_readcount++;
			if (m_readcount == 2)
			{
				set_linkstate(0x330);
				m_readcount = 0;
			}
			return 0x01ff0000;

		case 0x330:
			// pre send 3
			return 0x00ff0000;

		case 0x321:
			// recv 2
			offset = m_link_offset[1];
			vc_log("VUNIT_COMM: read-3.2 %02x.@ %u\n", m_link_buffer[1][offset], offset);
			result = m_link_buffer[1][offset] << 16;
			if ((offset % 2))
				result |= 0x01000000;
			m_readcount++;
			if (m_readcount == 2)
			{
				m_readcount = 0;
				m_link_offset[1] += 1;
			}
			if (m_link_offset[1] >= m_link_length[1])
			{
				set_linkstate(0x322);
			}
			return result;

		case 0x322:
			// after recv 2
			m_readcount++;
			if (m_readcount == 2)
			{
				set_linkstate(0x310);
				m_readcount = 0;
			}
			return 0x01ff0000;


		case 0x310:
			// pre recv 1
			m_readcount++;
			if (m_readcount == 2)
			{
				set_linkstate(0x311);
				m_readcount = 0;
				m_link_offset[0] = 1;
				// (MAME: "if (m_framesync && m_link_alive[0]) wait_recv_ready(0);")
					recv_begin(0);
			}
			return 0x00ff0000;

		case 0x311:
			// recv 1
			offset = m_link_offset[0];
			vc_log("VUNIT_COMM: read-3.1 %02x.@ %u\n", m_link_buffer[0][offset], offset);
			result = m_link_buffer[0][offset] << 16;
			if ((offset % 2))
				result |= 0x01000000;
			m_readcount++;
			if (m_readcount == 2)
			{
				m_readcount = 0;
				m_link_offset[0] += 1;
			}
			if (m_link_offset[0] >= m_link_length[0])
			{
				set_linkstate(0x312);
			}
			return result;

		case 0x312:
			// after recv 1
			m_readcount++;
			if (m_readcount == 2)
			{
				set_linkstate(0x303);
				m_readcount = 0;
			}
			return 0x01ff0000;

		case 0x304:
			return 0x00850000;

		case 0x305:
			// if 0x002a0000 will send 0x20000000
			// if 0x00d50000 will send 0x22000000
			return 0x002a0000;

// ------------------------------------------------

		case 0x400:
			// comms idle
			return 0x00000000;

		case 0x401:
			// handshake 1
			return 0x00aa0000;

		case 0x402:
			// handshake 2
			return 0x005f0000;

		case 0x431:
			// recv 3
			offset = m_link_offset[2];
			vc_log("VUNIT_COMM: read-4.3 %02x.@ %u\n", m_link_buffer[2][offset], offset);
			result = m_link_buffer[2][offset] << 16;
			if ((offset % 2))
				result |= 0x01000000;
			m_readcount++;
			if (m_readcount == 2)
			{
				m_readcount = 0;
				m_link_offset[2] += 1;
			}
			if (m_link_offset[2] >= m_link_length[2])
			{
				set_linkstate(0x432);
			}
			return result;

		case 0x432:
			// after recv 3
			m_readcount++;
			if (m_readcount == 2)
			{
				set_linkstate(0x420);
				m_readcount = 0;
			}
			return 0x01ff0000;

		case 0x420:
			// pre recv 2
			m_readcount++;
			if (m_readcount == 2)
			{
				set_linkstate(0x421);
				m_readcount = 0;
				m_link_offset[1] = 1;
				// (MAME: "if (m_framesync && m_link_alive[1]) wait_recv_ready(1);")
					recv_begin(1);
			}
			return 0x00ff0000;

		case 0x421:
			// recv 2
			offset = m_link_offset[1];
			vc_log("VUNIT_COMM: read-4.2 %02x.@ %u\n", m_link_buffer[1][offset], offset);
			result = m_link_buffer[1][offset] << 16;
			if ((offset % 2))
				result |= 0x01000000;
			m_readcount++;
			if (m_readcount == 2)
			{
				m_readcount = 0;
				m_link_offset[1] += 1;
			}
			if (m_link_offset[1] >= m_link_length[1])
			{
				set_linkstate(0x422);
			}
			return result;

		case 0x422:
			// after recv 2
			m_readcount++;
			if (m_readcount == 2)
			{
				set_linkstate(0x410);
				m_readcount = 0;
			}
			return 0x01ff0000;


		case 0x410:
			// pre recv 1
			m_readcount++;
			if (m_readcount == 2)
			{
				set_linkstate(0x411);
				m_readcount = 0;
				m_link_offset[0] = 1;
				// (MAME: "if (m_framesync && m_link_alive[0]) wait_recv_ready(0);")
					recv_begin(0);
			}
			return 0x00ff0000;

		case 0x411:
			// recv 1
			offset = m_link_offset[0];
			vc_log("VUNIT_COMM: read-4.1 %02x.@ %u\n", m_link_buffer[0][offset], offset);
			result = m_link_buffer[0][offset] << 16;
			if ((offset % 2))
				result |= 0x01000000;
			m_readcount++;
			if (m_readcount == 2)
			{
				m_readcount = 0;
				m_link_offset[0] += 1;
			}
			if (m_link_offset[0] >= m_link_length[0])
			{
				set_linkstate(0x412);
			}
			return result;

		case 0x412:
			// after recv 1
			m_readcount++;
			if (m_readcount == 2)
			{
				set_linkstate(0x403);
				m_readcount = 0;
			}
			return 0x01ff0000;

		case 0x404:
			return 0x00850000;

		case 0x405:
			// if 0x002a0000 will send 0x10000000
			// if 0x00d50000 will send 0x11000000
			return 0x002a0000;

		default:
			return 0;
	}
}

void VunitComm::data_w_offroadc(uint32_t data)
{
	uint8_t ctrl = (data >> 24) & 0xff;
	uint8_t payload = (data >> 16) & 0xff;

	// check if comms enabled
	if (!(m_flags & 0x20))
		return;

	if (m_linkstate == 0x00)
	{
		switch (ctrl & 0xf0)
		{
			case 0x80:
				m_linkid = 1;
				set_linkstate(0x100);
				vc_log("VUNIT_COMM: we are cab 1 - MASTER.\n");
				break;

			case 0x40:
				m_linkid = 2;
				set_linkstate(0x200);
				vc_log("VUNIT_COMM: we are cab 2 - SLAVE.\n");
				break;

			case 0x20:
				m_linkid = 3;
				set_linkstate(0x300);
				vc_log("VUNIT_COMM: we are cab 3 - SLAVE.\n");
				break;

			case 0x10:
				m_linkid = 4;
				set_linkstate(0x400);
				vc_log("VUNIT_COMM: we are cab 4 - SLAVE.\n");
				break;
		}
	}

	uint16_t offset;
	switch (m_linkstate)
	{
		case 0x100:
			// start of communication
			// 0xaa = handshake
			if (ctrl == 0x80 && payload == 0xaa)
			{
				set_linkstate(0x101);
			}
			break;

		case 0x101:
			// handshake
			// 0x5c = 2 players
			// 0x5e = 3 players
			// 0x5f = 4 players
			if (ctrl == 0x80 && payload == 0x5f)
			{
				// recv 4
				set_linkstate(0x140);
				m_readcount = 0;
			}
			break;

		case 0x110:
			// pre send 1
			// 80 + 10
			if (ctrl == 0x90 && payload == 0xff)
			{
				set_linkstate(0x111);
				m_link_offset[0] = 1;
				m_link_length[0] = 1;
			}
			break;

		case 0x111:
			// send 1
			offset = m_link_offset[0];
			vc_log("VUNIT_COMM: send-1 %02x @ %u\n", payload, offset);
			m_link_buffer[0][offset] = payload;
			offset++;
			m_link_offset[0] = m_link_length[0] = offset;
			if (offset == 41)
			{
				set_linkstate(0x112);
				comm_tick();
			}
			break;

		case 0x112:
			// after send 1
			if (ctrl == 0x80 && payload == 0xff)
			{
				set_linkstate(0x150);
			}
			break;

		case 0x150:
			if (ctrl == 0x80 && payload == 0x85)
			{
				set_linkstate(0x151);
			}
			break;

		case 0x151:
			if (ctrl == 0x80 && payload == 0x2a)
			{
				set_linkstate(0x100);
			}
			break;

// ------------------------------------------------

		case 0x200:
			// comms idle
			// 44ff0000 @ 0000ccd4.
			if (ctrl == 0x44)
			{
				set_linkstate(0x201);
			}
			break;

		case 0x201:
			// handshake 1
			if (ctrl == 0x40)
			{
				set_linkstate(0x202);
			}
			break;

		case 0x202:
			// handshake 2
			if (ctrl == 0x00)
			{
				set_linkstate(0x240);
				m_readcount = 0;
			}
			break;

		case 0x220:
			// pre send 2
			if (ctrl == 0x10 && payload == 0xff)
			{
				set_linkstate(0x221);
				m_link_offset[1] = 1;
				m_link_length[1] = 1;
			}
			break;

		case 0x221:
			// send 2
			offset = m_link_offset[1];
			vc_log("VUNIT_COMM: send-2 %02x @ %u\n", payload, offset);
			m_link_buffer[1][offset] = payload;
			offset++;
			m_link_offset[1] = m_link_length[1] = offset;
			if (offset == 41)
			{
				set_linkstate(0x222);
				comm_tick();
			}
			break;

		case 0x222:
			// after send 2
			if (ctrl == 0x00 && payload == 0xff)
			{
				set_linkstate(0x211);
				m_readcount = 0;
				m_link_offset[0] = 1;
				// (MAME: "if (m_framesync && m_link_alive[0]) wait_recv_ready(0);")
					recv_begin(0);
			}
			break;

		case 0x203:
			if (ctrl == 0x40)
			{
				set_linkstate(0x204);
			}
			break;

		case 0x204:
			if (ctrl == 0x40)
			{
				set_linkstate(0x205);
				m_readcount = 0;
			}
			break;

		case 0x205:
			if (ctrl == 0x40)
			{
				set_linkstate(0x200);
			}
			break;

// ------------------------------------------------

		case 0x300:
			// comms idle
			// 22ff0000 @ 0000ccd4.
			if (ctrl == 0x22)
			{
				set_linkstate(0x301);
			}
			break;

		case 0x301:
			// handshake 1
			if (ctrl == 0x20)
			{
				set_linkstate(0x302);
			}
			break;

		case 0x302:
			// handshake 2
			if (ctrl == 0x00)
			{
				set_linkstate(0x340);
				m_readcount = 0;
			}
			break;

		case 0x330:
			// pre send 3
			if (ctrl == 0x10 && payload == 0xff)
			{
				set_linkstate(0x331);
				m_link_offset[2] = 1;
				m_link_length[2] = 1;
			}
			break;

		case 0x331:
			// send 3
			offset = m_link_offset[2];
			vc_log("VUNIT_COMM: send-3 %02x @ %u\n", payload, offset);
			m_link_buffer[2][offset] = payload;
			offset++;
			m_link_offset[2] = m_link_length[2] = offset;
			if (offset == 41)
			{
				set_linkstate(0x332);
				comm_tick();
			}
			break;

		case 0x332:
			// after send 3
			if (ctrl == 0x00 && payload == 0xff)
			{
				set_linkstate(0x321);
				m_readcount = 0;
				m_link_offset[1] = 1;
				// (MAME: "if (m_framesync && m_link_alive[1]) wait_recv_ready(1);")
					recv_begin(1);
			}
			break;

		case 0x303:
			if (ctrl == 0x20)
			{
				set_linkstate(0x304);
			}
			break;

		case 0x304:
			if (ctrl == 0x20)
			{
				set_linkstate(0x305);
				m_readcount = 0;
			}
			break;

		case 0x305:
			if (ctrl == 0x20)
			{
				set_linkstate(0x300);
			}
			break;

// ------------------------------------------------

		case 0x400:
			// comms idle
			// 11ff0000 @ 0000ccd4.
			if (ctrl == 0x11)
			{
				set_linkstate(0x401);
			}
			break;

		case 0x401:
			// handshake 1
			if (ctrl == 0x10)
			{
				set_linkstate(0x402);
			}
			break;

		case 0x402:
			// handshake 2
			if (ctrl == 0x00)
			{
				set_linkstate(0x440);
				m_readcount = 0;
			}
			break;

		case 0x440:
			// pre send 4
			if (ctrl == 0x10 && payload == 0xff)
			{
				set_linkstate(0x441);
				m_link_offset[3] = 1;
				m_link_length[3] = 1;
			}
			break;

		case 0x441:
			// send 4
			offset = m_link_offset[3];
			vc_log("VUNIT_COMM: send-4 %02x @ %u\n", payload, offset);
			m_link_buffer[3][offset] = payload;
			offset++;
			m_link_offset[3] = m_link_length[3] = offset;
			if (offset == 41)
			{
				set_linkstate(0x442);
				comm_tick();
			}
			break;

		case 0x442:
			// after send 4
			if (ctrl == 0x00 && payload == 0xff)
			{
				set_linkstate(0x431);
				m_readcount = 0;
				m_link_offset[2] = 1;
				// (MAME: "if (m_framesync && m_link_alive[2]) wait_recv_ready(2);")
					recv_begin(2);
			}
			break;

		case 0x403:
			if (ctrl == 0x10)
			{
				set_linkstate(0x404);
			}
			break;

		case 0x404:
			if (ctrl == 0x10)
			{
				set_linkstate(0x405);
				m_readcount = 0;
			}
			break;

		case 0x405:
			if (ctrl == 0x10)
			{
				set_linkstate(0x400);
			}
			break;

		default:
			break;
	}
}

void VunitComm::flags_w_offroadc(uint32_t data)
{
	uint8_t newflags = (data >> 24) & 0xff;
	if (newflags != m_flags)
	{
		switch (newflags)
		{
			case 0x20:
				vc_log("VUNIT_COMM: we are READING.\n");
				break;

			case 0x60:
				vc_log("VUNIT_COMM: we are WRITING.\n");
				break;
		}
	}
}

uint8_t VunitComm::get_linkcount_crusnwld()
{
	return ((dsw_read() >> 3) & 0x0003) + 1;
}

uint32_t VunitComm::get_linkmask_crusnwld()
{
	uint8_t linkcount = get_linkcount_crusnwld();
	switch (linkcount)
	{
		case 2:
			return 0x02000000;

		case 3:
			return 0x06000000;

		case 4:
			return 0x0e000000;

		default:
			return 0x00000000;
	}
}

bool VunitComm::get_linkenabled_offroadc()
{
	return dsw_read() && 0x0020;
}

void VunitComm::set_linkstate(uint16_t newstate)
{
	if (m_linkstate != newstate)
	{
		vc_log("VUNIT_COMM: linkstate %x to %x.\n", m_linkstate, newstate);
		m_linkstate = newstate;
	}
}

void VunitComm::send_vsync(uint8_t state)
{
	unsigned data_size = 0x0300;
	m_buffer0[0] = 0xff;
	m_buffer0[1] = state;
	send_frame(data_size);
}


// ------------------------------------------------ the transport ------------------------------------------------
//
// A room: the host listens and every guest connects to it. A packet is 0x300 bytes ([0] the cabinet it is from, or FF
// for the master's picture pulse; [2FE] the length). The host passes each guest's packets on to the other guests, so
// every cabinet gets every other cabinet's packets once and never its own - what the ring does by forwarding.
// Everything is polled from the game's own accesses to the link (comm_tick), without a thread.

// A game begins to read cabinet idx's packet. On the cabinets the two games meet for every exchange (COMM.ASM: the
// master waits for the slave's C0, the slave for C2): each packet is read once, by the main loop pass it was sent
// in, and the games count on it - Cruis'n USA sends "I am at the line" (CB_BONUS_SYNC3) and READY / SET / GO once
// each, and waits for the answer to "do we race together" for 30 frames (INTRO.ASM), without a second try.
// MAME's device keeps the newest packet per cabinet: of two that arrive between two reads (the internet delivers in
// bursts, the other PC may be faster) the first is lost; when none arrived the last is read again - a second
// CB_START_GAME is answered with "no". The user and a friend, 27 November 2026: both cars at the line, no "Ready,
// Set, Go"; here with 250 ms between two games on one PC the host stayed at the line (11 December 2026).
// So for Cruis'n USA and Cruis'n World, whose packets are lists of messages: everything that has arrived since the
// last read is read now, as one packet (join_packets) - nothing is lost and nothing waits, a packet that waits is a
// thirtieth of a second by which the other car is behind and by which those 30 frames get shorter. When nothing has
// arrived the game reads a packet without messages. With `framesync` it waits for one first (a quarter of a second
// at most). Off Road Challenge's packets are one cabinet's state of 40 bytes: the newest, as in MAME's device.
void VunitComm::recv_begin(uint8_t idx)
{
	if (m_framesync && m_link_alive[idx]) wait_recv_ready(idx);
	else if (m_rx_state == 2 && m_tx_state == 2) comm_tick();
	auto &q = m_pend[idx];
	// (testing: VUNITCOMM_MAME=1 is MAME's device for all three games - the newest packet, the last one again)
	static const bool as_mame = std::getenv("VUNITCOMM_MAME") != nullptr;
	if (m_linktype == 3 || as_mame) while (q.size() > 1) { q.pop_front(); m_stat_overrun++; }
	else while (q.size() > 1 && join_packets(q[0], q[1], m_linktype == 2 ? 354 : 560)) { q.pop_front(); m_stat_joined++; }
	if (!q.empty())
	{
		std::memcpy(m_link_buffer[idx], q.front().data(), 0x300);
		m_link_length[idx] = m_link_buffer[idx][0x2fe] << 8 | m_link_buffer[idx][0x2ff];
		q.pop_front();
		m_stat_given++;
	}
	else
	{
		m_stat_again++;
		if (m_linktype != 3 && !as_mame && m_link_length[idx] > 7)
		{
			// (one data word of two CB_NULL, "do nothing", and its sum)
			static const uint8_t nothing[8] = {0x00, 0x01, 0xff, 0xfe, 0x00, 0x00, 0x00, 0x00};
			std::memcpy(m_link_buffer[idx] + 1, nothing, sizeof nothing);
			m_link_length[idx] = 9;
		}
	}
	m_link_ready[idx] = q.empty() ? 0 : 1;
}

// Two packets of Cruis'n USA or Cruis'n World as one: `later` gets the messages of `first` in front of its own.
// A packet is (COMM.ASM): the number of data words and its complement, two bytes each; the data, a list of messages
// filled up to a whole word with CB_NULL (00, COMMQ.ASM: "do nothing (padder)"), so two lists in a row are a list;
// the sum of the data bytes in two bytes. (The framing was checked on 1145 packets of Cruis'n USA and 1338 of
// Cruis'n World, 11 December 2026.) `most` is the data a game takes: Cruis'n USA's buffer is 600 bytes
// (COMM_BUFFER_SIZE), so 560; Cruis'n World's is not known - 354 is the longest it sent itself, and with 528 the
// game of one of four cabinets stopped (twice out of two runs, 100 to 200 ms between them). False, and nothing
// changed, when one of the two is not such a packet or the two together are longer than that.
bool VunitComm::join_packets(const std::array<uint8_t, 0x300> &first, std::array<uint8_t, 0x300> &later, size_t most)
{
	const uint8_t *data[2]; size_t size[2];
	const std::array<uint8_t, 0x300> *both[2] = {&first, &later};
	for (int i = 0; i < 2; i++)
	{
		const uint8_t *f = both[i]->data();
		const size_t length = size_t(f[0x2fe]) << 8 | f[0x2ff];           // (the place after the packet's last byte)
		if (length < 1 + 4 + 2 + 2 || length > 0x2fe) return false;
		const size_t words = size_t(f[1]) << 8 | f[2];
		if ((words ^ (size_t(f[3]) << 8 | f[4])) != 0xffff || words * 2 != length - 7) return false;
		data[i] = f + 5; size[i] = words * 2;
		unsigned sum = 0;
		for (size_t j = 0; j < size[i]; j++) sum += data[i][j];
		if ((sum & 0xffff) != (unsigned(f[5 + size[i]]) << 8 | f[6 + size[i]])) return false;
	}
	const size_t n = size[0] + size[1];
	if (n > most) return false;
	uint8_t out[0x300];
	std::memcpy(out, data[0], size[0]);
	std::memcpy(out + size[0], data[1], size[1]);
	unsigned sum = 0;
	for (size_t j = 0; j < n; j++) sum += out[j];
	uint8_t *f = later.data();
	f[1] = uint8_t(n / 2 >> 8); f[2] = uint8_t(n / 2); f[3] = uint8_t(~f[1]); f[4] = uint8_t(~f[2]);
	std::memcpy(f + 5, out, n);
	f[5 + n] = uint8_t(sum >> 8); f[6 + n] = uint8_t(sum);
	f[0x2fe] = uint8_t((n + 7) >> 8); f[0x2ff] = uint8_t(n + 7);
	return true;
}

void VunitComm::wait_recv_ready(uint8_t idx)
{
	// (MAME's version waits without end; a cabinet that has gone must not stop the game: a quarter of a second)
	const double until = now_seconds() + 0.25;
	while (m_link_ready[idx] == 0)
	{
		if (m_rx_state == 2 && m_tx_state == 2 && now_seconds() < until)
		{
			comm_tick();
			if (m_link_ready[idx] == 0) Sleep(0);
		}
		else
		{
			if (now_seconds() >= until) m_link_alive[idx] = 0;
			return;
		}
	}
}

bool VunitComm::start(bool host, const std::string &address, int port, std::string &error)
{
	stop();
	WSADATA wsa;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { error = "no network (WSAStartup)"; return false; }
	m_address = address;
	m_port = port;
	if (host)
	{
		SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
		if (s == INVALID_SOCKET) { error = "no socket"; return false; }
		BOOL yes = TRUE;
		setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&yes), sizeof yes);
		sockaddr_in a{};
		a.sin_family = AF_INET;
		a.sin_addr.s_addr = htonl(INADDR_ANY);
		a.sin_port = htons(u_short(port));
		u_long nb = 1;
		if (bind(s, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0 || listen(s, 4) != 0 || ioctlsocket(s, FIONBIO, &nb) != 0)
		{
			room::log("link: NOT hosting - TCP port %d cannot be listened on: %s", port, room::wsa_text(WSAGetLastError()).c_str());
			error = "port " + std::to_string(port) + " cannot be opened (in use?)";
			closesocket(s);
			return false;
		}
		m_listen = uintptr_t(s);
		// (the same port number on UDP, for the question that looks for rooms on the local network; a room without it
		// still works, it is only not found by that question)
		const SOCKET u = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
		if (u != INVALID_SOCKET)
		{
			setsockopt(u, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&yes), sizeof yes);
			if (bind(u, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0 && ioctlsocket(u, FIONBIO, &nb) == 0) m_udp = uintptr_t(u);
			else closesocket(u);
		}
	}
	m_mode = host ? 1 : 2;
	m_next_try = 0;
	m_tries = 0;
	m_lag = std::getenv("VUNITCOMM_LAG") ? std::atof(std::getenv("VUNITCOMM_LAG")) / 1000.0 : 0.0;
	// (testing: VUNITCOMM_BURST=<ms> hands the arriving packets on only every that many milliseconds, all at once)
	m_burst = std::getenv("VUNITCOMM_BURST") ? std::atof(std::getenv("VUNITCOMM_BURST")) / 1000.0 : 0.0;
	m_lagq.clear();
	if (host) room::log("link: this game hosts on TCP port %d (found on the local network: %s)", port, m_udp != ~uintptr_t(0) ? "yes" : "no, UDP port not free");
	else room::log("link: this game joins the host's game at %s:%d", address.c_str(), port);
	return true;
}

void VunitComm::stop()
{
	for (Peer &p : m_peers) closesocket(SOCKET(p.sock));
	m_peers.clear();
	if (m_listen != ~uintptr_t(0)) closesocket(SOCKET(m_listen));
	m_listen = ~uintptr_t(0);
	if (m_udp != ~uintptr_t(0)) closesocket(SOCKET(m_udp));
	m_udp = ~uintptr_t(0);
	m_rxq.clear();
	for (auto &q : m_pend) q.clear();
	if (m_mode) WSACleanup();
	m_mode = 0;
	m_rx_state = m_tx_state = 0;
}

void VunitComm::drop(size_t i)
{
	vc_log("VUNIT_COMM: a connection has ended\n");
	closesocket(SOCKET(m_peers[i].sock));
	m_peers.erase(m_peers.begin() + ptrdiff_t(i));
}

bool VunitComm::send_to(Peer &p, const uint8_t *data, size_t n)
{
	// A cabinet reads only while its game talks to the link: while it loads a track it does not, and what is sent to it
	// piles up. So packets wait here, and when more than 64 of them wait the oldest go: each packet is a cabinet's
	// state at that moment, and an old one is of no use. (Sending straight away and giving up after a tenth of a second
	// ended the connection whenever the other game was loading.)
	if (data) p.out.insert(p.out.end(), data, data + n);
	while (p.out.size() > 64 * 0x300)
	{
		const ptrdiff_t first = p.sent ? 0x300 : 0;   // (a packet that has begun to go stays whole)
		m_stat_lost++;
		p.out.erase(p.out.begin() + first, p.out.begin() + first + 0x300);
	}
	while (p.sent < p.out.size())
	{
		const int r = send(SOCKET(p.sock), reinterpret_cast<const char *>(p.out.data() + p.sent), int(p.out.size() - p.sent), 0);
		if (r > 0) { p.sent += size_t(r); continue; }
		if (WSAGetLastError() != WSAEWOULDBLOCK) return false;
		break;
	}
	// (what has gone is taken off in whole packets, so that the place of a packet's beginning stays known)
	const size_t whole = p.sent / 0x300 * 0x300;
	if (whole) { p.out.erase(p.out.begin(), p.out.begin() + ptrdiff_t(whole)); p.sent -= whole; }
	return true;
}

void VunitComm::check_sockets()
{
	if (!m_mode) return;
	auto prepare = [](SOCKET s) {
		u_long nb = 1;
		ioctlsocket(s, FIONBIO, &nb);
		BOOL yes = TRUE;
		setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&yes), sizeof yes);
		setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<const char *>(&yes), sizeof yes);
	};
	if (m_mode == 1)
	{
		for (int k = 0; k < 8 && m_udp != ~uintptr_t(0); k++)
		{
			char q[64];
			sockaddr_in from{};
			socklen_t flen = sizeof from;
			const int n = recvfrom(SOCKET(m_udp), q, sizeof q, 0, reinterpret_cast<sockaddr *>(&from), &flen);
			if (n <= 0) break;
			if (!lan_reply.empty() && size_t(n) == lan_question.size() && std::memcmp(q, lan_question.data(), size_t(n)) == 0)
				sendto(SOCKET(m_udp), lan_reply.data(), int(lan_reply.size()), 0, reinterpret_cast<sockaddr *>(&from), flen);
		}
		for (;;)
		{
			sockaddr_in from{};
			socklen_t flen = sizeof from;
			const SOCKET s = accept(SOCKET(m_listen), reinterpret_cast<sockaddr *>(&from), &flen);
			if (s == INVALID_SOCKET) break;
			char who[64] = "?";
			inet_ntop(AF_INET, &from.sin_addr, who, sizeof who);
			// the guest's cabinet: the lowest number no other guest has (the host is 1); a full room turns it away
			const int most = room_cabinets < 2 ? 2 : room_cabinets > 4 ? 4 : room_cabinets;
			int cabinet = 0;
			for (int c = 2; c <= most && !cabinet; c++)
			{
				bool taken = false;
				for (const Peer &p : m_peers) taken |= p.cabinet == c;
				if (!taken) cabinet = c;
			}
			if (!cabinet) { room::log("link: %s turned away - all %d cabinets are taken", who, most); closesocket(s); continue; }
			room::log("link: the game at %s has joined as cabinet %d of %d", who, cabinet, most);
			prepare(s);
			m_peers.push_back({uintptr_t(s), {}, {}, 0, cabinet});
			// (a packet of the usual size that no game sends: FE, the guest's cabinet, the cabinets of the room)
			uint8_t tell[0x300] = {0xfe, uint8_t(cabinet), uint8_t(most)};
			send_to(m_peers.back(), tell, sizeof tell);
			vc_log("VUNIT_COMM: a guest has joined as cabinet %d (%d guests)\n", cabinet, int(m_peers.size()));
		}
	}
	else if (m_peers.empty() && now_seconds() >= m_next_try)
	{
		// (one attempt a second, each for at most a quarter of a second)
		m_next_try = now_seconds() + 1.0;
		addrinfo hints{}, *res = nullptr;
		hints.ai_family = AF_INET;
		hints.ai_socktype = SOCK_STREAM;
		if (getaddrinfo(m_address.c_str(), std::to_string(m_port).c_str(), &hints, &res) == 0 && res)
		{
			const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
			if (s != INVALID_SOCKET)
			{
				prepare(s);
				connect(s, res->ai_addr, int(res->ai_addrlen));
				int code = WSAETIMEDOUT;
				if (sock_connect_wait(s, 250000, code))
				{
					m_peers.push_back({uintptr_t(s), {}, {}, 0, 1});
					vc_log("VUNIT_COMM: joined %s:%d\n", m_address.c_str(), m_port);
					room::log("link: connected to the host's game at %s:%d (attempt %d)", m_address.c_str(), m_port, m_tries + 1);
					m_tries = 0;
				}
				else
				{
					closesocket(s);
					// (one attempt a second: the first is written down, then every tenth)
					if (m_tries++ % 10 == 0) room::log("link: the host's game at %s:%d is not reached (attempt %d): %s", m_address.c_str(), m_port, m_tries, room::wsa_text(code).c_str());
				}
			}
			freeaddrinfo(res);
		}
		else if (m_tries++ % 10 == 0) room::log("link: the address %s is not known (attempt %d)", m_address.c_str(), m_tries);
	}
	// what has arrived, as whole packets; the host passes each on to the other guests
	for (size_t i = 0; i < m_peers.size();)
	{
		Peer &p = m_peers[i];
		bool gone = false;
		int why = 0;
		for (;;)
		{
			char buf[0x600];
			const int r = recv(SOCKET(p.sock), buf, sizeof buf, 0);
			if (r > 0) { p.in.insert(p.in.end(), buf, buf + r); continue; }
			if (r == 0 || WSAGetLastError() != WSAEWOULDBLOCK) { gone = true; why = r == 0 ? 0 : WSAGetLastError(); }
			break;
		}
		if (!gone && !p.out.empty() && !send_to(p, nullptr, 0)) { gone = true; why = WSAGetLastError(); }   // (what still waits to go out)
		while (p.in.size() >= 0x300)
		{
			std::array<uint8_t, 0x300> f;
			std::memcpy(f.data(), p.in.data(), 0x300);
			p.in.erase(p.in.begin(), p.in.begin() + 0x300);
			if (f[0] == 0xfe)   // (the host's word to a guest: its cabinet and the room's size - not the games' business)
			{
				if (m_mode == 2)
				{
					if (m_assigned != f[1] || m_assigned_cabinets != f[2]) room::log("link: the host says this game is cabinet %d of %d", int(f[1]), int(f[2]));
					m_assigned = f[1]; m_assigned_cabinets = f[2];
				}
				continue;
			}
			if (m_lag > 0 || m_burst > 0) { double due = now_seconds() + m_lag; if (m_burst > 0) due = (double(int64_t(due / m_burst)) + 1.0) * m_burst; m_lagq.push_back({due, f}); } else m_rxq.push_back(f);
			frames_in++;
			{
				const double t = now_seconds();
				if (m_stat_last_rx > 0 && t - m_stat_last_rx > m_stat_gap) m_stat_gap = t - m_stat_last_rx;
				m_stat_last_rx = t;
				if (f[0] == 0xff) m_stat_vsync++;
			}
			if (m_mode == 1)
				for (size_t j = 0; j < m_peers.size(); j++)
					if (j != i) send_to(m_peers[j], f.data(), 0x300);
		}
		if (gone)
		{
			room::log("link: the connection to %s has ended after %llu packets in, %llu out: %s", m_mode == 1 ? ("cabinet " + std::to_string(p.cabinet)).c_str() : "the host's game",
			          (unsigned long long)frames_in, (unsigned long long)frames_out, room::wsa_text(why).c_str());
			drop(i);
		}
		else i++;
	}
	while (!m_lagq.empty() && m_lagq.front().first <= now_seconds()) { m_rxq.push_back(m_lagq.front().second); m_lagq.pop_front(); }
	if (m_peers.empty()) { m_stat_next = 0; m_stat_last_rx = 0; }
	else if (const double t = now_seconds(); m_stat_next == 0) { m_stat_next = t + 10.0; m_stat_in = frames_in; m_stat_out = frames_out; m_stat_gap = 0; m_stat_vsync = 0; m_stat_lost = 0; m_stat_given = m_stat_again = m_stat_overrun = m_stat_joined = 0; }
	else if (t >= m_stat_next)
	{
		room::log("link: the last 10 seconds - %llu packets in (%llu of them the master's frame signal), %llu out, longest pause between arriving packets %d ms, "
		          "%llu outgoing packets dropped because the other side did not take them; the game read %llu packets and %llu times none, %llu wait, %llu were read together with the next, %llu were dropped; cabinet %d, link state %03X",
		          (unsigned long long)(frames_in - m_stat_in), (unsigned long long)m_stat_vsync, (unsigned long long)(frames_out - m_stat_out), int(m_stat_gap * 1000.0),
		          (unsigned long long)m_stat_lost, (unsigned long long)m_stat_given, (unsigned long long)m_stat_again, (unsigned long long)(m_pend[0].size() + m_pend[1].size() + m_pend[2].size() + m_pend[3].size()), (unsigned long long)m_stat_joined, (unsigned long long)m_stat_overrun, int(m_linkid), unsigned(m_linkstate));
		m_stat_next = t + 10.0; m_stat_in = frames_in; m_stat_out = frames_out; m_stat_gap = 0; m_stat_vsync = 0; m_stat_lost = 0; m_stat_given = m_stat_again = m_stat_overrun = m_stat_joined = 0;
	}
	m_rx_state = m_tx_state = m_peers.empty() ? 0 : 2;
}

void VunitComm::comm_tick()
{
	check_sockets();

	if (m_rx_state == 2 && m_tx_state == 2)
	{
		unsigned data_size = 0x0300;
		unsigned recv = read_frame(data_size);
		while (recv > 0)
		{
			// check if valid id
			uint8_t idx = m_buffer0[0];
			if (idx > 0 && idx <= 4)
			{
				// if not own message
				if (idx != m_linkid)
				{
					// (MAME's device copies the message into the cabinet's buffer here, over the one before it whether
					// the game has read that or not. The packets wait in a line instead: recv_begin, at the end of this file.)
					unsigned buffer = idx - 1;
					std::array<uint8_t, 0x300> f;
					std::memcpy(f.data(), m_buffer0, 0x300);
					m_pend[buffer].push_back(f);
					if (m_pend[buffer].size() > kPendMost) { m_pend[buffer].pop_front(); m_stat_overrun++; }
					m_link_ready[buffer] = 1;
					m_link_alive[buffer] = 1;
					// (MAME's ring passes the message on to the next cabinet here; the host of the room has done that)
				}
			}
			else if (idx == 0xff)
			{
				if (m_linkid != 1)
				{
					// VSYNC
					m_intcount = 1;
				}
			}
			recv = read_frame(data_size);
		}

		if (m_linkid > 0x00 && m_linkid <= 4)
		{
			unsigned buffer = m_linkid - 1;
			if (m_link_length[buffer] > 0x00)
			{
				m_link_buffer[buffer][0] = m_linkid;
				for (unsigned j = 0x00 ; j < data_size ; j++)
				{
					m_buffer0[j] = m_link_buffer[buffer][j];
				}
				m_buffer0[0x2fe] = m_link_length[buffer] >> 8;
				m_buffer0[0x2ff] = m_link_length[buffer] & 0xff;
				vc_log("VUNIT_COMM: send m_link_length[%d] = %u.\n", buffer, m_link_length[buffer]);
				m_link_length[buffer] = 0;
				send_frame(data_size);
			}
		}
	}
}

void VunitComm::raw_send(const uint8_t *data, size_t n)
{
	if (!m_mode) return;
	std::memset(m_buffer0, 0, sizeof m_buffer0);
	std::memcpy(m_buffer0, data, std::min<size_t>(n, sizeof m_buffer0));
	send_frame(0x300);
}

bool VunitComm::raw_recv(std::array<uint8_t, 0x300> &out)
{
	if (m_rxq.empty()) return false;
	out = m_rxq.front();
	m_rxq.pop_front();
	return true;
}

unsigned VunitComm::read_frame(unsigned data_size)
{
	if (m_rxq.empty())
		return 0;
	std::memcpy(m_buffer0, m_rxq.front().data(), data_size);
	m_rxq.pop_front();
	return data_size;
}

void VunitComm::send_frame(unsigned data_size)
{
	for (size_t i = 0; i < m_peers.size();)
	{
		if (send_to(m_peers[i], m_buffer0, data_size)) i++; else drop(i);
	}
	frames_out++;
}
