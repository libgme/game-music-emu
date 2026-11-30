// Game_Music_Emu https://bitbucket.org/mpyne/game-music-emu/

#include "Kss_Emu.h"

#include "blargg_endian.h"
#include <string.h>
#include <algorithm>

/* Copyright (C) 2006 Shay Green. This module is free software; you
can redistribute it and/or modify it under the terms of the GNU Lesser
General Public License as published by the Free Software Foundation; either
version 2.1 of the License, or (at your option) any later version. This
module is distributed in the hope that it will be useful, but WITHOUT ANY
WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
FOR A PARTICULAR PURPOSE. See the GNU Lesser General Public License for more
details. You should have received a copy of the GNU Lesser General Public
License along with this module; if not, write to the Free Software Foundation,
Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA */

#include "blargg_source.h"

static long const clock_rate = 3579545;
// static int const osc_count = Ay_Apu::osc_count + Scc_Apu::osc_count;

using std::min;
using std::max;

Kss_Emu::Kss_Emu()
{
	sms.psg = 0;
	sms.fm = 0;
	msx.psg = 0;
	msx.scc = 0;
	msx.music = 0;
	set_type( gme_kss_type );

	memset( unmapped_read, 0xFF, sizeof unmapped_read );
}

Kss_Emu::~Kss_Emu() { unload(); }

void Kss_Emu::unload()
{
	delete sms.psg;
	sms.psg = 0;
	delete sms.fm;
	sms.fm = 0;
	delete msx.psg;
	msx.psg = 0;
	delete msx.scc;
	msx.scc = 0;
	delete msx.music;
	msx.music = 0;
	Classic_Emu::unload();
}

// Track info

static void copy_kss_fields( Kss_Emu::header_t const& h, track_info_t* out )
{
	const char* system = "MSX";
	if ( h.device_flags & 0x02 )
	{
		system = "Sega Master System";
		if ( h.device_flags & 0x04 )
			system = "Game Gear";

		if ( h.device_flags & 0x01 )
			system = "Sega Mega Drive";
	}
	Gme_File::copy_field_( out->system, system );
}

blargg_err_t Kss_Emu::track_info_( track_info_t* out, int ) const
{
	copy_kss_fields( header_, out );
	return 0;
}

static blargg_err_t check_kss_header( void const* header )
{
	if ( memcmp( header, "KSCC", 4 ) && memcmp( header, "KSSX", 4 ) )
		return gme_wrong_file_type;
	return 0;
}

struct Kss_File : Gme_Info_
{
	Kss_Emu::header_t header_;

	Kss_File() { set_type( gme_kss_type ); }

	blargg_err_t load_( Data_Reader& in )
	{
		blargg_err_t err = in.read( &header_, Kss_Emu::header_size );
		if ( err )
			return (err == in.eof_error ? gme_wrong_file_type : err);
		return check_kss_header( &header_ );
	}

	blargg_err_t track_info_( track_info_t* out, int ) const
	{
		copy_kss_fields( header_, out );
		return 0;
	}
};

static Music_Emu* new_kss_emu () { return BLARGG_NEW Kss_Emu ; }
static Music_Emu* new_kss_file() { return BLARGG_NEW Kss_File; }

static gme_type_t_ const gme_kss_type_ = { "MSX", 256, &new_kss_emu, &new_kss_file, "KSS", 0x03 };
extern gme_type_t const gme_kss_type = &gme_kss_type_;


// Setup

void Kss_Emu::update_gain()
{
	double g = gain();
	if ( msx.music || sms.fm )
	{
		g *= 0.3;
	}
	else
	{
		g *= 1.4;
		if ( scc_accessed )
			g *= 1.5;
	}
	if ( msx.psg )
		msx.psg->volume( g );
	if ( msx.scc )
		msx.scc->volume( g );
	if ( msx.music )
		msx.music->volume( g );
	if ( sms.psg )
		sms.psg->volume( g );
	if ( sms.fm )
		sms.fm->volume( g );
}

static blargg_err_t new_opl_apu( Opl_Apu::type_t type, Opl_Apu** out )
{
	check( !*out );
	CHECK_ALLOC( *out = BLARGG_NEW( Opl_Apu ) );
	blip_time_t const period = 72;
	int const rate = clock_rate / period;
	return (*out)->init( rate * period, rate, period, type );
}

blargg_err_t Kss_Emu::load_( Data_Reader& in )
{
	memset( &header_, 0, sizeof header_ );
	blaarg_static_assert( offsetof (header_t,device_flags) == header_size - 1, "KSS Header layout incorrect!" );
	blaarg_static_assert( offsetof (ext_header_t,msx_audio_vol) == ext_header_size - 1, "KSS Extended Header layout incorrect!" );
	RETURN_ERR( rom.load( in, header_size, STATIC_CAST(header_t*,&header_), 0 ) );

	RETURN_ERR( check_kss_header( header_.tag ) );

	if ( header_.tag [3] == 'C' )
	{
		if ( header_.extra_header )
		{
			header_.extra_header = 0;
			set_warning( "Unknown data in header" );
		}
		if ( header_.device_flags & ~0x0F )
		{
			header_.device_flags &= 0x0F;
			set_warning( "Unknown data in header" );
		}
	}
	else if ( header_.extra_header )
	{
		if ( header_.extra_header != ext_header_size )
		{
			header_.extra_header = 0;
			set_warning( "Invalid extra_header_size" );
		}
		else
		{
			memcpy( header_.data_size, rom.begin(), ext_header_size );
		}
	}

	if ( header_.tag [3] == 'X' && header_.extra_header )
		set_track_count( get_le16( header_.last_track ) + 1 );

	scc_enabled = 0xC000;
	if ( header_.device_flags & 0x04 )
		scc_enabled = 0;

	if ( header_.device_flags & 0x02 ) // Sega Master System
	{
		int const osc_count = Sms_Apu::osc_count + Opl_Apu::osc_count;
		static const char* const names [osc_count] = {
			"Square 1", "Square 2", "Square 3", "Noise", "FM"
		};
		set_voice_names( names );

		static int const types [osc_count] = {
			wave_type+1, wave_type+3, wave_type+2, mixed_type+1, wave_type+0
		};
		set_voice_types( types );

		set_voice_count( Sms_Apu::osc_count );

		if ( !sms.psg )
			CHECK_ALLOC( sms.psg = BLARGG_NEW( Sms_Apu ) );

		// sms.fm
		if ( header().device_flags & 0x01 )
		{
			set_voice_count( osc_count );
			RETURN_ERR( new_opl_apu( Opl_Apu::type_smsfmunit, &sms.fm ) );
		}
	}
	else // MSX
	{
		int const osc_count = Ay_Apu::osc_count + Opl_Apu::osc_count;
		static const char* const names [osc_count] = {
			"Square 1", "Square 2", "Square 3", "FM"
		};
		set_voice_names( names );

		static int const types [osc_count] = {
			wave_type+1, wave_type+3, wave_type+2, wave_type+0
		};
		set_voice_types( types );

		set_voice_count( Ay_Apu::osc_count );

		if (!msx.psg)
			CHECK_ALLOC( msx.psg = BLARGG_NEW( Ay_Apu ) );

		// msx.music
		if ( header().device_flags & 0x01 )
		{
			set_voice_count( osc_count );
			RETURN_ERR( new_opl_apu( Opl_Apu::type_msxmusic, &msx.music ) );
		}

		// msx.audio
		if ( header().device_flags & 0x08 )
		{
			set_warning( "MSX audio not supported" );
		}

		if ( !(header().device_flags & 0x80) )
		{
			int const osc_count = Ay_Apu::osc_count + Scc_Apu::osc_count;
			static const char* const names [osc_count] = {
				"Square 1", "Square 2", "Square 3",
				"Wave 1", "Wave 2", "Wave 3", "Wave 4", "Wave 5"
			};
			set_voice_names( names );

			static int const types [osc_count] = {
				wave_type+1, wave_type+3, wave_type+2,
				wave_type+0, wave_type+4, wave_type+5, wave_type+6, wave_type+7
			};
			set_voice_types( types );

			set_voice_count( osc_count );

			if (!msx.scc)
				CHECK_ALLOC( msx.scc = BLARGG_NEW( Scc_Apu ) );
		}
	}

	set_silence_lookahead( 6 );
	if ( sms.fm || msx.music )
	{
		if ( !Opl_Apu::supported() )
			set_warning( "FM sound not supported" );
		else
			set_silence_lookahead( 3 ); // Opl_Apu is really slow
	}

	return setup_buffer( ::clock_rate );
}

void Kss_Emu::update_eq( blip_eq_t const& eq )
{
	if ( msx.psg )
		msx.psg->treble_eq( eq );
	if ( msx.scc )
		msx.scc->treble_eq( eq );
	if ( msx.music )
		msx.music->treble_eq( eq );
	if ( sms.psg )
		sms.psg->treble_eq( eq );
	if ( sms.fm )
		sms.fm->treble_eq( eq );
}

void Kss_Emu::set_voice( int i, Blip_Buffer* center, Blip_Buffer* left, Blip_Buffer* right )
{
	if ( sms.psg ) // Sega Master System
	{
		if ( i < sms.psg->osc_count )
		{
			sms.psg->osc_output( i, center, left, right );
			return;
		}

		i -= sms.psg->osc_count;
		if ( sms.fm && i < sms.fm->osc_count )
			sms.fm->set_output( i, center, NULL, NULL );
	}
	else if ( msx.psg ) // MSX
	{
		if ( i < msx.psg->osc_count )
		{
			msx.psg->osc_output( i, center );
			return;
		}

		i -= msx.psg->osc_count;
		if ( msx.scc && i < msx.scc->osc_count )
			msx.scc->osc_output( i, center );
		if ( msx.music && i < msx.music->osc_count )
			msx.music->set_output( i, center, NULL, NULL );
	}
}

// Emulation

void Kss_Emu::set_tempo_( double t )
{
	blip_time_t period =
			(header_.device_flags & 0x40 ? ::clock_rate / 50 : ::clock_rate / 60);
	play_period = blip_time_t (period / t);
}

blargg_err_t Kss_Emu::start_track_( int track )
{
	RETURN_ERR( Classic_Emu::start_track_( track ) );

	memset( ram, 0xC9, 0x4000 );
	memset( ram + 0x4000, 0, sizeof ram - 0x4000 );

	// copy driver code to lo RAM
	static byte const bios [] = {
		0xD3, 0xA0, 0xF5, 0x7B, 0xD3, 0xA1, 0xF1, 0xC9, // $0001: WRTPSG
		0xD3, 0xA0, 0xDB, 0xA2, 0xC9                    // $0009: RDPSG
	};
	static byte const vectors [] = {
		0xC3, 0x01, 0x00,   // $0093: WRTPSG vector
		0xC3, 0x09, 0x00,   // $0096: RDPSG vector
	};
	memcpy( ram + 0x01, bios,    sizeof bios );
	memcpy( ram + 0x93, vectors, sizeof vectors );

	// copy non-banked data into RAM
	unsigned load_addr = get_le16( header_.load_addr );
	long orig_load_size = get_le16( header_.load_size );
	long load_size = min( orig_load_size, rom.file_size() );
	load_size = min( load_size, long (mem_size - load_addr) );
	if ( load_size != orig_load_size )
		set_warning( "Excessive data size" );
	memcpy( ram + load_addr, rom.begin() + header_.extra_header, load_size );

	rom.set_addr( -load_size - header_.extra_header );

	// check available bank data
	int32_t const bank_size = this->bank_size();
	int max_banks = (rom.file_size() - load_size + bank_size - 1) / bank_size;
	bank_count = header_.bank_mode & 0x7F;
	if ( bank_count > max_banks )
	{
		bank_count = max_banks;
		set_warning( "Bank data missing" );
	}
	//debug_printf( "load_size : $%X\n", load_size );
	//debug_printf( "bank_size : $%X\n", bank_size );
	//debug_printf( "bank_count: %d (%d claimed)\n", bank_count, header_.bank_mode & 0x7F );

	ram [idle_addr] = 0xFF;
	cpu::reset( unmapped_write, unmapped_read );
	cpu::map_mem( 0, mem_size, ram, ram );

	if ( msx.psg )
		msx.psg->reset();
	if ( msx.scc )
		msx.scc->reset();
	if ( msx.music )
		msx.music->reset();
	if ( sms.psg )
		sms.psg->reset();
	if ( sms.fm )
		sms.fm->reset();
	r.sp = 0xF380;
	ram [--r.sp] = idle_addr >> 8;
	ram [--r.sp] = idle_addr & 0xFF;
	r.b.a = track;
	r.pc = get_le16( header_.init_addr );
	next_play = play_period;
	scc_accessed = false;
	gain_updated = false;
	update_gain();
	msx.psg_latch = 0;
	msx.music_latch = 0;
	sms.fm_latch = 0;

	return 0;
}

void Kss_Emu::set_bank( int logical, int physical )
{
	unsigned const bank_size = this->bank_size();

	unsigned addr = 0x8000;
	if ( logical && bank_size == 8 * 1024 )
		addr = 0xA000;

	physical -= header_.first_bank;
	if ( (unsigned) physical >= (unsigned) bank_count )
	{
		byte* data = ram + addr;
		cpu::map_mem( addr, bank_size, data, data );
	}
	else
	{
		long phys = physical * (int32_t) bank_size;
		for ( unsigned offset = 0; offset < bank_size; offset += page_size )
			cpu::map_mem( addr + offset, page_size,
					unmapped_write, rom.at_addr( phys + offset ) );
	}
}

void Kss_Emu::cpu_write( unsigned addr, int data )
{
	data &= 0xFF;
	switch ( addr )
	{
	case 0x9000:
		set_bank( 0, data );
		return;

	case 0xB000:
		set_bank( 1, data );
		return;
	}

	int scc_addr = (addr & 0xDFFF) ^ 0x9800;
	if ( msx.scc && scc_addr < msx.scc->reg_count )
	{
		scc_accessed = true;
		msx.scc->write( time(), scc_addr, data );
		return;
	}

	debug_printf( "LD ($%04X),$%02X\n", addr, data );
}

void kss_cpu_write( Kss_Cpu* cpu, unsigned addr, int data )
{
	*cpu->write( addr ) = data;
	if ( (addr & STATIC_CAST(Kss_Emu&,*cpu).scc_enabled) == 0x8000 )
		STATIC_CAST(Kss_Emu&,*cpu).cpu_write( addr, data );
}

void kss_cpu_out( Kss_Cpu* cpu, cpu_time_t time, unsigned addr, int data )
{
	data &= 0xFF;
	Kss_Emu& emu = STATIC_CAST(Kss_Emu&,*cpu);
	switch ( addr & 0xFF )
	{
	case 0xA0:
		emu.msx.psg_latch = data & 0x0F;
		return;

	case 0xA1:
		if ( emu.msx.psg )
		{
			GME_APU_HOOK( &emu, emu.msx.psg_latch, data );
			emu.msx.psg->write( time, emu.msx.psg_latch, data );
			return;
		}
		break;

	case 0x06:
		if ( emu.sms.psg && (emu.header_.device_flags & 0x04) )
		{
			emu.sms.psg->write_ggstereo( time, data );
			return;
		}
		break;

	case 0x7E:
	case 0x7F:
		if ( emu.sms.psg )
		{
			GME_APU_HOOK( &emu, 16, data );
			emu.sms.psg->write_data( time, data );
			return;
		}
		break;

	case 0x7C:
		emu.msx.music_latch = data;
		return;

	case 0x7D:
		if ( emu.msx.music )
		{
			GME_APU_HOOK( &emu, emu.msx.music_latch, data );
			emu.msx.music->write_data( time, emu.msx.music_latch, data );
			return;
			
		}
		break;

	case 0xF0:
		emu.sms.fm_latch = data;
		return;

	case 0xF1:
		if ( emu.sms.fm )
		{
			GME_APU_HOOK( &emu, emu.sms.fm_latch, data );
			emu.sms.fm->write_data( time, emu.sms.fm_latch, data );
			return;
			
		}
		break;

	case 0xFE:
		emu.set_bank( 0, data );
		return;

	#ifndef NDEBUG
	case 0xA8: // PPI
		return;
	#endif
	}

	debug_printf( "OUT $%04X,$%02X\n", addr, data );
}

int kss_cpu_in( Kss_Cpu*, cpu_time_t, unsigned addr )
{
	//Kss_Emu& emu = STATIC_CAST(Kss_Emu&,*cpu);
	//switch ( addr & 0xFF )
	//{
	//}

	debug_printf( "IN $%04X\n", addr );
	return 0;
}

// Emulation

blargg_err_t Kss_Emu::run_clocks( blip_time_t& duration, int )
{
	while ( time() < duration )
	{
		blip_time_t end = min( duration, next_play );
		cpu::run( min( duration, next_play ) );
		if ( r.pc == idle_addr )
			set_time( end );

		if ( time() >= next_play )
		{
			next_play += play_period;
			if ( r.pc == idle_addr )
			{
				if ( !gain_updated )
				{
					gain_updated = true;
					if ( scc_accessed )
						update_gain();
				}

				ram [--r.sp] = idle_addr >> 8;
				ram [--r.sp] = idle_addr & 0xFF;
				r.pc = get_le16( header_.play_addr );
				GME_FRAME_HOOK( this );
			}
		}
	}

	duration = time();
	next_play -= duration;
	check( next_play >= 0 );
	adjust_time( -duration );
	if ( msx.psg )
		msx.psg->end_frame( duration );
	if ( msx.scc )
		msx.scc->end_frame( duration );
	if ( msx.music )
		msx.music->end_frame( duration );
	if ( sms.psg )
		sms.psg->end_frame( duration );
	if ( sms.fm )
		sms.fm->end_frame( duration );

	return 0;
}
