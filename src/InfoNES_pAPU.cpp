/*===================================================================*/
/*                                                                   */
/*  InfoNES_pAPU.cpp : InfoNES Sound Emulation Function              */
/*                                                                   */
/*  2000/05/29  InfoNES Project ( based on DarcNES and NesterJ )     */
/*                                                                   */
/*===================================================================*/

/*-------------------------------------------------------------------*/
/*  Include files                                                    */
/*-------------------------------------------------------------------*/
#include "K6502.h"
#include "K6502_rw.h"
#include "InfoNES_System.h"
#include "InfoNES_pAPU.h"

/*-------------------------------------------------------------------*/
/*   APU Event resources                                             */
/*-------------------------------------------------------------------*/

struct ApuEvent_t ApuEventQueue[ APU_EVENT_MAX ];
static int cur_event;
static DWORD audio_frame_start;
static unsigned audio_frame_cycles;

/*-------------------------------------------------------------------*/
/*   APU Register Write Functions                                    */
/*-------------------------------------------------------------------*/

static void ApuQueueWrite(BYTE type, BYTE value)
{
  if (cur_event >= APU_EVENT_MAX)
    return;
  // g_wPassedClocks is relative to the current CPU step, not to VBlank.
  const DWORD elapsed = K6502_CycleBase + g_wPassedClocks - audio_frame_start;
  ApuEventQueue[cur_event].time = elapsed < audio_frame_cycles ? elapsed : audio_frame_cycles - 1;
  ApuEventQueue[cur_event].type = type;
  ApuEventQueue[cur_event].data = value;
  ++cur_event;
}

void ApuWriteRegister(WORD addr, BYTE value)
{
  ApuQueueWrite(addr & 0x1f, value);
}

void ApuWriteControl(WORD, BYTE value)
{
  ApuQueueWrite(APUET_W_CTRL, value);
}

/*-------------------------------------------------------------------*/
/*   APU resources                                                   */
/*-------------------------------------------------------------------*/

BYTE wave_buffers[5][735];      /* 44100 / 60 = 735 samples per sync */

BYTE ApuCtrl;
BYTE ApuCtrlNew;

/*-------------------------------------------------------------------*/
/*   APU Quality resources                                           */
/*-------------------------------------------------------------------*/

int ApuQuality;

DWORD ApuPulseMagic;
DWORD ApuTriangleMagic;
DWORD ApuNoiseMagic;
unsigned int ApuSamplesPerSync;
unsigned int ApuCyclesPerSample;
unsigned int ApuSampleRate;
DWORD ApuCycleRate;

struct ApuQualityData_t 
{
  DWORD pulse_magic;
  DWORD triangle_magic;
  DWORD noise_magic;
  unsigned int samples_per_sync;
  unsigned int cycles_per_sample;
  unsigned int sample_rate;
  DWORD cycle_rate;
} ApuQual[] = {
  { 0xa2567000, 0xa2567000, 0xa2567000, 183, 164, 11025, 1062658 },
  { 0x512b3800, 0x512b3800, 0x512b3800, 367,  82, 22050, 531329 },
  { 0x289d9c00, 0x289d9c00, 0x289d9c00, 735,  41, 44100, 265664 },
};

/*-------------------------------------------------------------------*/
/*  Rectangle Wave #1 resources                                      */
/*-------------------------------------------------------------------*/
BYTE ApuC1a, ApuC1b;

DWORD ApuC1Skip;
DWORD ApuC1Index;
BYTE  ApuC1EnvDivider;
BYTE  ApuC1EnvVol;
BYTE  ApuC1Atl;
BYTE  ApuC1SweepDivider;
bool  ApuC1EnvStart, ApuC1SweepReload;
DWORD ApuC1Freq;   

/*-------------------------------------------------------------------*/
/*  Rectangle Wave #2 resources                                      */
/*-------------------------------------------------------------------*/
BYTE ApuC2a, ApuC2b;

DWORD ApuC2Skip;
DWORD ApuC2Index;
BYTE  ApuC2EnvDivider;
BYTE  ApuC2EnvVol;
BYTE  ApuC2Atl;   
BYTE  ApuC2SweepDivider;
bool  ApuC2EnvStart, ApuC2SweepReload;
DWORD ApuC2Freq;   

/*-------------------------------------------------------------------*/
/*  Triangle Wave resources                                          */
/*-------------------------------------------------------------------*/
BYTE ApuC3a, ApuC3b, ApuC3c, ApuC3d;

DWORD ApuC3Skip;
DWORD ApuC3Index;
BYTE  ApuC3Atl;
DWORD ApuC3Llc;                             /* Linear Length Counter */
BYTE  ApuC3WriteLatency;
BYTE  ApuC3CounterStarted;

/*-------------------------------------------------------------------*/
/*  Noise resources                                                  */
/*-------------------------------------------------------------------*/
BYTE ApuC4a, ApuC4b, ApuC4c, ApuC4d;

DWORD ApuC4Sr;                                     /* Shift register */
DWORD ApuC4Fdc;                          /* Frequency divide counter */
DWORD ApuC4Skip;
DWORD ApuC4Index;
BYTE  ApuC4Atl;
BYTE  ApuC4EnvVol;
BYTE  ApuC4EnvDivider;
bool  ApuC4EnvStart;

/*-------------------------------------------------------------------*/
/*  DPCM resources                                                   */
/*-------------------------------------------------------------------*/
BYTE  ApuC5Reg[4];
BYTE  ApuC5Enable;
BYTE  ApuC5Looping;
BYTE  ApuC5CurByte;
BYTE  ApuC5DpcmValue;

int   ApuC5Freq;
int   ApuC5Phaseacc;

WORD  ApuC5Address, ApuC5CacheAddr;
int   ApuC5DmaLength, ApuC5CacheDmaLength;

/*-------------------------------------------------------------------*/
/*  Wave Data                                                        */
/*-------------------------------------------------------------------*/
// Bit zero is the start of the eight-step pulse sequence (12.5/25/50/75%).
static const BYTE pulse_duty[4] = { 0x02, 0x06, 0x1e, 0xf9 };

BYTE triangle_50[0x20] = {
  0x00, 0x10, 0x20, 0x30,
  0x40, 0x50, 0x60, 0x70,
  0x80, 0x90, 0xa0, 0xb0,
  0xc0, 0xd0, 0xe0, 0xf0,
  0xff, 0xef, 0xdf, 0xcf,
  0xbf, 0xaf, 0x9f, 0x8f,
  0x7f, 0x6f, 0x5f, 0x4f,
  0x3f, 0x2f, 0x1f, 0x0f,
};

/*-------------------------------------------------------------------*/
/*  Active Time Left Data                                            */
/*-------------------------------------------------------------------*/
BYTE ApuAtl[0x20] = 
{
  5, 127, 10, 1, 19,  2, 40,  3, 80,  4, 30,  5, 7,  6, 13,  7,
  6,   8, 12, 9, 24, 10, 48, 11, 96, 12, 36, 13, 8, 14, 16, 15,
};

/*-------------------------------------------------------------------*/
/* Frequency Limit of Rectangle Channels                             */
/*-------------------------------------------------------------------*/
WORD ApuFreqLimit[8] = 
{
   0x3FF, 0x555, 0x666, 0x71C, 0x787, 0x7C1, 0x7E0, 0x7F0
};

static void ApuClockEnvelope(BYTE control, bool &start, BYTE &divider, BYTE &volume)
{
  if (start) {
    start = false;
    divider = control & 15;
    volume = 15;
  } else if (divider != 0) {
    --divider;
  } else {
    divider = control & 15;
    if (volume != 0)
      --volume;
    else if (control & 0x20)
      volume = 15;
  }
}

static void ApuClockSweep(BYTE control, bool first_pulse, bool &reload, BYTE &divider,
                          DWORD &period, DWORD &step)
{
  const unsigned shift = control & 7;
  const bool negate = (control & 8) != 0;
  if (divider == 0 && (control & 0x80) && shift && period >= 8 &&
      (negate || period <= ApuFreqLimit[shift])) {
    const DWORD change = period >> shift;
    // The first pulse subtracts one extra on a negative sweep.
    period = negate ? period - change - first_pulse : period + change;
    step = (ApuPulseMagic << 1) / (period + 1);
  }
  if (divider == 0 || reload) {
    divider = (control >> 4) & 7;
    reload = false;
  } else {
    --divider;
  }
}

/*-------------------------------------------------------------------*/
/* Noise Frequency Lookup Table                                      */
/*-------------------------------------------------------------------*/
DWORD ApuNoiseFreq[ 16 ] =
{
     4,    8,   16,   32,   64,   96,  128,  160,
   202,  254,  380,  508,  762, 1016, 2034, 4068
};

/*-------------------------------------------------------------------*/
/* DMC Transfer Clocks Table                                          */
/*-------------------------------------------------------------------*/
DWORD ApuDpcmCycles[ 16 ] = 
{
  428, 380, 340, 320, 286, 254, 226, 214,
  190, 160, 142, 128, 106,  85,  72,  54
};

/*===================================================================*/
/*                                                                   */
/*      ApuRenderingWave1() : Rendering Rectangular Wave #1          */
/*                                                                   */
/*===================================================================*/

/*-------------------------------------------------------------------*/
/* Write registers of rectangular wave #1                            */
/*-------------------------------------------------------------------*/

int ApuWriteWave1( int cycles, int event )
{
    /* APU Reg Write Event */
    while ( ( event < cur_event ) && ( ApuEventQueue[event].time < cycles ) ) 
    {
      if ( ( ApuEventQueue[event].type & APUET_MASK ) == APUET_C1 ) 
      {
	switch ( ApuEventQueue[event].type & 0x03 ) 
        {
	case 0:
	  ApuC1a = ApuEventQueue[event].data;
	  break;

	case 1:
	  ApuC1b = ApuEventQueue[event].data;
	  ApuC1SweepReload = true;
	  break;
	  
	case 2:
	  ApuC1Freq = (ApuC1Freq & 0x700) | ApuEventQueue[event].data;
	  ApuC1Skip = (ApuPulseMagic << 1) / (ApuC1Freq + 1);
	  break;
	  
	case 3:
	  ApuC1Freq = (ApuC1Freq & 0xff) | ((ApuEventQueue[event].data & 7) << 8);
	  ApuC1Skip = (ApuPulseMagic << 1) / (ApuC1Freq + 1);
	  if (ApuCtrlNew & 1)
	    ApuC1Atl = ApuAtl[ApuEventQueue[event].data >> 3] * 2;
	  ApuC1Index = 0;
	  ApuC1EnvStart = true;
	  break;
	}
      } 
      else if ( ApuEventQueue[event].type == APUET_W_CTRL ) 
      {
	ApuCtrlNew = ApuEventQueue[event].data;

	if( !(ApuEventQueue[event].data&(1<<0)) ) {
	  ApuC1Atl = 0;
	}
      }
      event++;
    }
    return event;
}

/*-------------------------------------------------------------------*/
/* Rendering rectangular wave #1                                     */
/*-------------------------------------------------------------------*/

void ApuRenderingWave1( void )
{
  int cycles = 0;
  int event = 0;
  unsigned frame_phase = 0, quarter = 0;

  /* note: 41 CPU cycles occur between increments of i */
  ApuCtrlNew = ApuCtrl;
  for ( unsigned int i = 0; i < ApuSamplesPerSync; i++ ) 
  {
    /* Write registers */
    cycles += ApuCyclesPerSample;
    event = ApuWriteWave1( cycles, event );

    // Approximate the APU frame counter: envelope at 240 Hz; length and
    // sweep at 120 Hz. The old unsigned countdowns never ticked.
    frame_phase += 4;
    if (frame_phase >= ApuSamplesPerSync) {
      frame_phase -= ApuSamplesPerSync;
      ApuClockEnvelope(ApuC1a, ApuC1EnvStart, ApuC1EnvDivider, ApuC1EnvVol);
      if ((++quarter & 1) == 0) {
        if (ApuC1Atl && !ApuC1Hold)
          --ApuC1Atl;
        ApuClockSweep(ApuC1b, true, ApuC1SweepReload, ApuC1SweepDivider, ApuC1Freq, ApuC1Skip);
      }
    }

    const unsigned high = (pulse_duty[ApuC1a >> 6] >> (ApuC1Index >> 26)) & 1;
    ApuC1Index = (ApuC1Index + ApuC1Skip) & 0x1fffffff;
    if (high && ApuC1Atl && ApuC1Freq >= 8 && (ApuC1SweepIncDec || ApuC1Freq <= ApuC1FreqLimit)) {
      const unsigned volume = ApuC1a & 0x10 ? ApuC1Vol : ApuC1EnvVol;
      wave_buffers[0][i] = 17 * volume;
    } else {
      wave_buffers[0][i] = 0;
    }
  }
}

/*===================================================================*/
/*                                                                   */
/*      ApuRenderingWave2() : Rendering Rectangular Wave #2          */
/*                                                                   */
/*===================================================================*/

/*-------------------------------------------------------------------*/
/* Write registers of rectangular wave #2                           */
/*-------------------------------------------------------------------*/

int ApuWriteWave2( int cycles, int event )
{
    /* APU Reg Write Event */
    while ( ( event < cur_event ) && ( ApuEventQueue[event].time < cycles ) ) 
    {
      if ( ( ApuEventQueue[event].type & APUET_MASK ) == APUET_C2 ) 
      {
	switch ( ApuEventQueue[event].type & 0x03 ) 
        {
	case 0:
	  ApuC2a = ApuEventQueue[event].data;
	  break;

	case 1:
	  ApuC2b = ApuEventQueue[event].data;
	  ApuC2SweepReload = true;
	  break;
	  
	case 2:
	  ApuC2Freq = (ApuC2Freq & 0x700) | ApuEventQueue[event].data;
	  ApuC2Skip = (ApuPulseMagic << 1) / (ApuC2Freq + 1);
	  break;
	  
	case 3:
	  ApuC2Freq = (ApuC2Freq & 0xff) | ((ApuEventQueue[event].data & 7) << 8);
	  ApuC2Skip = (ApuPulseMagic << 1) / (ApuC2Freq + 1);
	  if (ApuCtrlNew & 2)
	    ApuC2Atl = ApuAtl[ApuEventQueue[event].data >> 3] * 2;
	  ApuC2Index = 0;
	  ApuC2EnvStart = true;
	  break;
	}
      } 
      else if ( ApuEventQueue[event].type == APUET_W_CTRL ) 
      {
	ApuCtrlNew = ApuEventQueue[event].data;

	if( !(ApuEventQueue[event].data&(1<<1)) ) {
	  ApuC2Atl = 0;
	}
      }
      event++;
    }
    return event;
}

/*-------------------------------------------------------------------*/
/* Rendering rectangular wave #2                                     */
/*-------------------------------------------------------------------*/

void ApuRenderingWave2( void )
{
  int cycles = 0;
  int event = 0;
  unsigned frame_phase = 0, quarter = 0;

  /* note: 41 CPU cycles occur between increments of i */
  ApuCtrlNew = ApuCtrl;
  for ( unsigned int i = 0; i < ApuSamplesPerSync; i++ ) 
  {
    /* Write registers */
    cycles += ApuCyclesPerSample;
    event = ApuWriteWave2( cycles, event );

    frame_phase += 4;
    if (frame_phase >= ApuSamplesPerSync) {
      frame_phase -= ApuSamplesPerSync;
      ApuClockEnvelope(ApuC2a, ApuC2EnvStart, ApuC2EnvDivider, ApuC2EnvVol);
      if ((++quarter & 1) == 0) {
        if (ApuC2Atl && !ApuC2Hold)
          --ApuC2Atl;
        ApuClockSweep(ApuC2b, false, ApuC2SweepReload, ApuC2SweepDivider, ApuC2Freq, ApuC2Skip);
      }
    }

    const unsigned high = (pulse_duty[ApuC2a >> 6] >> (ApuC2Index >> 26)) & 1;
    ApuC2Index = (ApuC2Index + ApuC2Skip) & 0x1fffffff;
    if (high && ApuC2Atl && ApuC2Freq >= 8 && (ApuC2SweepIncDec || ApuC2Freq <= ApuC2FreqLimit)) {
      const unsigned volume = ApuC2a & 0x10 ? ApuC2Vol : ApuC2EnvVol;
      wave_buffers[1][i] = 17 * volume;
    } else {
      wave_buffers[1][i] = 0;
    }
  }
}

/*===================================================================*/
/*                                                                   */
/*      ApuRenderingWave3() : Rendering Triangle Wave                */
/*                                                                   */
/*===================================================================*/

/*-------------------------------------------------------------------*/
/* Write registers of triangle wave #3                              */
/*-------------------------------------------------------------------*/

int ApuWriteWave3( int cycles, int event )
{
  /* APU Reg Write Event */
  while (( event < cur_event ) && ( ApuEventQueue[event].time < cycles ) ) 
  {
    if ( ( ApuEventQueue[event].type & APUET_MASK ) == APUET_C3 ) 
    {
      switch ( ApuEventQueue[event].type & 3 ) 
      {
      case 0:
	ApuC3a = ApuEventQueue[event].data;
	ApuC3Llc = ApuC3LinearLength;
	break;

      case 1:
	ApuC3b = ApuEventQueue[event].data;
	break;

      case 2:
	ApuC3c = ApuEventQueue[event].data;
	if ( ApuC3Freq ) 
        {
	  ApuC3Skip = ApuTriangleMagic / ApuC3Freq;
	} else {
	  ApuC3Skip = 0;  
	}
	break;

      case 3:
	ApuC3d = ApuEventQueue[event].data;
	ApuC3Atl = ApuC3LengthCounter;
	if ( ApuC3Freq ) 
	{
	  ApuC3Skip = ApuTriangleMagic / ApuC3Freq;
	} else {
	  ApuC3Skip = 0;
	}
      }
    } else if ( ApuEventQueue[event].type == APUET_W_CTRL ) {
      ApuCtrlNew = ApuEventQueue[event].data;

      if( !(ApuEventQueue[event].data&(1<<2)) ) {
	ApuC3Atl = 0;
	ApuC3Llc = 0;
      }
    }
    event++;
  }
  return event;
}

/*-------------------------------------------------------------------*/
/* Rendering triangle wave #3                                        */
/*-------------------------------------------------------------------*/

void ApuRenderingWave3( void )
{
  int cycles = 0;
  int event = 0;
      
  /* note: 41 CPU cycles occur between increments of i */
  ApuCtrlNew = ApuCtrl;
  for ( unsigned int i = 0; i < ApuSamplesPerSync; i++) 
  {
    /* Write registers */
    cycles += ApuCyclesPerSample;
    event = ApuWriteWave3( cycles, event );

    /* Cutting Min Frequency */
    if ( ApuC3Freq < 8 )
    {
      wave_buffers[2][i] = 0;
      continue;
    }

    /* Counter Control */
    if ( ApuC3CounterStarted )
    {
      if ( ApuC3Atl > 0 && !ApuC3Holdnote ) 
      {
	ApuC3Atl--;
      }
      if ( ApuC3Llc > 0 )
      {
	ApuC3Llc--;
      }
    } else if ( !ApuC3Holdnote && ApuC3WriteLatency > 0 ) {
      if ( --ApuC3WriteLatency == 0 )
      {
	ApuC3CounterStarted = 0x01;
      }
    }

    /* Wave Rendering */
    if ( ( ApuCtrlNew & 0x04 ) && ( ( ApuC3Atl > 0 || ApuC3Holdnote ) && ApuC3Llc > 0 ) ) 
    {
      ApuC3Index += ApuC3Skip;
      ApuC3Index &= 0x1fffffff;
      wave_buffers[2][i] = triangle_50[ ApuC3Index >> 24 ];
    } else {
      wave_buffers[2][i] = 0;
    }
  }
}

/*===================================================================*/
/*                                                                   */
/*      ApuRenderingWave4() : Rendering Noise                        */
/*                                                                   */
/*===================================================================*/

/*-------------------------------------------------------------------*/
/* Write registers of noise channel #4                              */
/*-------------------------------------------------------------------*/

int ApuWriteWave4( int cycles, int event )
{
  /* APU Reg Write Event */
  while ( (event < cur_event) && (ApuEventQueue[event].time < cycles) ) 
  {
    if ( ( ApuEventQueue[event].type & APUET_MASK ) == APUET_C4 ) 
    {
      switch (ApuEventQueue[event].type & 3) {
      case 0:
	ApuC4a = ApuEventQueue[event].data;
	break;

      case 1:
	ApuC4b = ApuEventQueue[event].data;
	break;

      case 2:
	ApuC4c = ApuEventQueue[event].data;

	if ( ApuC4Small ) {
	  ApuC4Sr = 0x001f;
	} else {
	  ApuC4Sr = 0x01ff;
	}

	/* Frequency */ 
	if ( ApuC4Freq ) {
	  ApuC4Skip = ApuNoiseMagic / ApuC4Freq;
	} else {
	  ApuC4Skip = 0;
	}
	break;

      case 3:
	ApuC4d = ApuEventQueue[event].data;

	/* Frequency */ 
	if ( ApuC4Freq ) {
	  ApuC4Skip = ApuNoiseMagic / ApuC4Freq;
	} else {
	  ApuC4Skip = 0;
	}
	if (ApuCtrlNew & 8)
	  ApuC4Atl = ApuC4LengthCounter;
	ApuC4EnvStart = true;
      }
    } else if (ApuEventQueue[event].type == APUET_W_CTRL) {
      ApuCtrlNew = ApuEventQueue[event].data;

      if( !(ApuEventQueue[event].data&(1<<3)) ) {
	ApuC4Atl = 0;
      }
    } 
    event++;
  }
  return event;
}

/*-------------------------------------------------------------------*/
/* Rendering noise channel #4                                        */
/*-------------------------------------------------------------------*/

void ApuRenderingWave4(void)
{
  int cycles = 0;
  int event = 0;
  unsigned frame_phase = 0, quarter = 0;

  ApuCtrlNew = ApuCtrl;
  for ( unsigned int i = 0; i < ApuSamplesPerSync; i++ ) 
  {
    /* Write registers */
    cycles += ApuCyclesPerSample;
    event = ApuWriteWave4( cycles, event );

    frame_phase += 4;
    if (frame_phase >= ApuSamplesPerSync) {
      frame_phase -= ApuSamplesPerSync;
      ApuClockEnvelope(ApuC4a, ApuC4EnvStart, ApuC4EnvDivider, ApuC4EnvVol);
      if ((++quarter & 1) == 0 && ApuC4Atl && !ApuC4Hold)
        --ApuC4Atl;
    }

    /* Wave Rendering */
    if ( ApuCtrlNew & 0x08 ) 
    {
      ApuC4Index += ApuC4Skip;
      if ( ApuC4Index > 0x1fffffff ) 
      {
	if ( ApuC4Small )            /* FIXME: may be wrong */
	{ 
	  ApuC4Sr |= ((!(ApuC4Sr & 1)) ^ (!(ApuC4Sr & 4))) << 5;
        } else {
	  ApuC4Sr |= ((!(ApuC4Sr & 1)) ^ (!(ApuC4Sr & 16))) << 9;
	}
	ApuC4Sr >>= 1;
      }
      ApuC4Index &= 0x1fffffff;

      if ( ApuC4Atl && ( ApuC4Sr & 1 ) ) 
      {
        wave_buffers[3][i] = ApuC4a & 0x10 ? ApuC4Vol : ApuC4EnvVol;
      } else {
	wave_buffers[3][i] = 0;
      }
    } else {
      wave_buffers[3][i] = 0;
    }
  }
}

/*===================================================================*/
/*                                                                   */
/*      ApuRenderingWave5() : Rendering DPCM channel #5              */
/*                                                                   */
/*===================================================================*/

/*-------------------------------------------------------------------*/
/* Write registers of DPCM channel #5                               */
/*-------------------------------------------------------------------*/

int ApuWriteWave5( int cycles, int event )
{
  /* APU Reg Write Event */
  while ( (event < cur_event) && (ApuEventQueue[event].time < cycles) ) 
  {
    if ( ( ApuEventQueue[event].type & APUET_MASK ) == APUET_C5 ) 
    {
      ApuC5Reg[ ApuEventQueue[event].type & 3 ] = ApuEventQueue[event].data;

      switch (ApuEventQueue[event].type & 3) {
      case 0:
	ApuC5Freq    = ApuDpcmCycles[ ( ApuEventQueue[event].data & 0x0F ) ] << 16;
	ApuC5Looping = ApuEventQueue[event].data & 0x40;
	break;
      case 1:
	ApuC5DpcmValue = ( ApuEventQueue[event].data & 0x7F ) >> 1;
	break;
      case 2:
	ApuC5CacheAddr = 0xC000 + (WORD)( ApuEventQueue[event].data << 6 );
	break;
      case 3:
	ApuC5CacheDmaLength = ( ( ApuEventQueue[event].data << 4 ) + 1 ) << 3;
	break;
      }
    } else if (ApuEventQueue[event].type == APUET_W_CTRL) {
      ApuCtrlNew = ApuEventQueue[event].data;

      if( !(ApuEventQueue[event].data&(1<<4)) ) {
	ApuC5Enable    = 0;
	ApuC5DmaLength = 0;
      } else {
	ApuC5Enable = 0xFF;
	if( !ApuC5DmaLength ) {
	  ApuC5Address   = ApuC5CacheAddr;
	  ApuC5DmaLength = ApuC5CacheDmaLength;
	}
      }
    }
    event++;
  }
  return event;
}

/*-------------------------------------------------------------------*/
/* Rendering DPCM channel #5                                         */
/*-------------------------------------------------------------------*/

void ApuRenderingWave5(void)
{
  int cycles = 0;
  int event = 0;

  ApuCtrlNew = ApuCtrl;
  for ( unsigned int i = 0; i < ApuSamplesPerSync; i++ ) 
  {
    /* Write registers */
    cycles += ApuCyclesPerSample;
    event = ApuWriteWave5( cycles, event );

    if( ApuC5DmaLength ) {
      ApuC5Phaseacc -= ApuCycleRate;

      while( ApuC5Phaseacc < 0 ) {
	ApuC5Phaseacc += ApuC5Freq;
	if( !( ApuC5DmaLength & 7 ) ) {
	  ApuC5CurByte = K6502_Read( ApuC5Address );
	  if( 0xFFFF == ApuC5Address )
	    ApuC5Address = 0x8000;
	  else
	    ApuC5Address++;
	}
	if( !(--ApuC5DmaLength) ) {
	  if( ApuC5Looping ) {
	    ApuC5Address = ApuC5CacheAddr;
	    ApuC5DmaLength = ApuC5CacheDmaLength;
	  } else {
	    ApuC5Enable = 0;
	    break;
	  }
	}

	// positive delta
	if( ApuC5CurByte & ( 1 << ((ApuC5DmaLength&7)^7)) ) {
	  if( ApuC5DpcmValue < 0x3F )
	    ApuC5DpcmValue += 1;
	} else {
	  // negative delta
	  if( ApuC5DpcmValue > 1 )
	    ApuC5DpcmValue -= 1;
	}
      }
    }

    /* Wave Rendering */
    wave_buffers[4][i] = (ApuCtrlNew & 0x10) ? (ApuC5Reg[1] & 1) + (ApuC5DpcmValue << 1) : 0;
  }
}


/*===================================================================*/
/*                                                                   */
/*     InfoNES_pApuVsync() : Callback Function per Vsync             */
/*                                                                   */
/*===================================================================*/

void InfoNES_pAPUVsync(void)
{
  ApuRenderingWave1();
  ApuRenderingWave2();
  ApuRenderingWave3();
  ApuRenderingWave4();
  ApuRenderingWave5();
    
  ApuCtrl = ApuCtrlNew;
    
  InfoNES_SoundOutput(ApuSamplesPerSync, 
		      wave_buffers[0], wave_buffers[1], wave_buffers[2], 
		      wave_buffers[3], wave_buffers[4]);

  audio_frame_start = K6502_CycleBase + g_wPassedClocks;
  cur_event = 0;
}

/*===================================================================*/
/*                                                                   */
/*            InfoNES_pApuInit() : Initialize pApu                   */
/*                                                                   */
/*===================================================================*/

void InfoNES_pAPUInit(void)
{
  /* Sound Hardware Init */
  InfoNES_SoundInit();

  ApuQuality = pAPU_QUALITY - 1;            // 1: 22050, 2: 44100 [samples/sec]

  ApuPulseMagic      = ApuQual[ ApuQuality ].pulse_magic;
  ApuTriangleMagic   = ApuQual[ ApuQuality ].triangle_magic;
  ApuNoiseMagic      = ApuQual[ ApuQuality ].noise_magic;
  ApuSamplesPerSync  = ApuQual[ ApuQuality ].samples_per_sync;
  ApuCyclesPerSample = ApuQual[ ApuQuality ].cycles_per_sample;
  ApuSampleRate      = ApuQual[ ApuQuality ].sample_rate;
  ApuCycleRate       = ApuQual[ ApuQuality ].cycle_rate;
	
  InfoNES_SoundOpen( ApuSamplesPerSync, ApuSampleRate );

  /*-------------------------------------------------------------------*/
  /* Initialize Rectangular, Noise Wave's Regs                         */
  /*-------------------------------------------------------------------*/
  ApuCtrl = ApuCtrlNew = 0;
  ApuC1a = ApuC1b = 0;
  ApuC2a = ApuC2b = 0;
  ApuC4a = ApuC4b = ApuC4c = ApuC4d = 0;

  ApuC1Skip = ApuC2Skip = ApuC4Skip = 0;
  ApuC1Index = ApuC2Index = ApuC4Index = 0;
  ApuC1EnvDivider = ApuC2EnvDivider = ApuC4EnvDivider = 0;
  ApuC1EnvVol = ApuC2EnvVol = ApuC4EnvVol = 0;
  ApuC1EnvStart = ApuC2EnvStart = ApuC4EnvStart = false;
  ApuC1Atl = ApuC2Atl = ApuC4Atl = 0;
  ApuC1SweepDivider = ApuC2SweepDivider = 0;
  ApuC1SweepReload = ApuC2SweepReload = false;
  ApuC1Freq = ApuC2Freq = 0;
  ApuC4Sr = ApuC4Fdc = 0;

  /*-------------------------------------------------------------------*/
  /*   Initialize Triangle Wave's Regs                                 */
  /*-------------------------------------------------------------------*/
  ApuC3a = ApuC3b = ApuC3c = ApuC3d = 0;
  ApuC3Atl = ApuC3Llc = 0;
  ApuC3WriteLatency = 3;                           /* Magic Number */
  ApuC3CounterStarted = 0x00;

  /*-------------------------------------------------------------------*/
  /*   Initialize DPCM's Regs                                          */
  /*-------------------------------------------------------------------*/
  ApuC5Reg[0] = ApuC5Reg[1] = ApuC5Reg[2] = ApuC5Reg[3] = 0;
  ApuC5Enable = ApuC5Looping = ApuC5CurByte = ApuC5DpcmValue = 0;
  ApuC5Freq = ApuDpcmCycles[0] << 16;
  ApuC5Phaseacc = 0;
  ApuC5Address = ApuC5CacheAddr = 0;
  ApuC5DmaLength = ApuC5CacheDmaLength = 0;

  /*-------------------------------------------------------------------*/
  /*   Initialize Wave Buffers                                         */
  /*-------------------------------------------------------------------*/
  InfoNES_MemorySet( (void *)wave_buffers[0], 0, 735 );  
  InfoNES_MemorySet( (void *)wave_buffers[1], 0, 735 );  
  InfoNES_MemorySet( (void *)wave_buffers[2], 0, 735 );  
  InfoNES_MemorySet( (void *)wave_buffers[3], 0, 735 );  
  InfoNES_MemorySet( (void *)wave_buffers[4], 0, 735 );  

  // InfoNES_Reset calls K6502_Reset after initializing the APU.
  audio_frame_start = 0;
  audio_frame_cycles = ApuSamplesPerSync * ApuCyclesPerSample;
  cur_event = 0;
}

/*===================================================================*/
/*                                                                   */
/*            InfoNES_pApuDone() : Finalize pApu                     */
/*                                                                   */
/*===================================================================*/

void InfoNES_pAPUDone(void)
{
  InfoNES_SoundClose();
}

/*
 * End of InfoNES_pAPU.cpp
 */
