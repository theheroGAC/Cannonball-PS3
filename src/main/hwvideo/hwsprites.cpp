#include "video.hpp"
#include "hwvideo/hwsprites.hpp"
#include "globals.hpp"
#include "frontend/config.hpp"

/***************************************************************************
    Video Emulation: OutRun Sprite Rendering Hardware.
    Based on MAME source code.

    Copyright Aaron Giles.
    All rights reserved.
***************************************************************************/

/*******************************************************************************************
*  Out Run/X-Board-style sprites
*
*      Offs  Bits               Usage
*       +0   e------- --------  Signify end of sprite list
*       +0   -h-h---- --------  Hide this sprite if either bit is set
*       +0   ----bbb- --------  Sprite bank
*       +0   -------t tttttttt  Top scanline of sprite + 256
*       +2   oooooooo oooooooo  Offset within selected sprite bank
*       +4   ppppppp- --------  Signed 7-bit pitch value between scanlines
*       +4   -------x xxxxxxxx  X position of sprite (position $BE is screen position 0)
*       +6   -s------ --------  Enable shadows
*       +6   --pp---- --------  Sprite priority, relative to tilemaps
*       +6   ------vv vvvvvvvv  Vertical zoom factor (0x200 = full size, 0x100 = half size, 0x300 = 2x size)
*       +8   y------- --------  Render from top-to-bottom (1) or bottom-to-top (0) on screen
*       +8   -f------ --------  Horizontal flip: read the data backwards if set
*       +8   --x----- --------  Render from left-to-right (1) or right-to-left (0) on screen
*       +8   ------hh hhhhhhhh  Horizontal zoom factor (0x200 = full size, 0x100 = half size, 0x300 = 2x size)
*       +E   dddddddd dddddddd  Scratch space for current address
*
*  Out Run only:
*       +A   hhhhhhhh --------  Height in scanlines - 1
*       +A   -------- -ccccccc  Sprite color palette
*
*  X-Board only:
*       +A   ----hhhh hhhhhhhh  Height in scanlines - 1
*       +C   -------- cccccccc  Sprite color palette
*
*  Final bitmap format:
*
*            -s------ --------  Shadow control
*            --pp---- --------  Sprite priority
*            ----cccc cccc----  Sprite color palette
*            -------- ----llll  4-bit pixel data
*
 *******************************************************************************************/


hwsprites::hwsprites()
{
}

hwsprites::~hwsprites()
{
}

void hwsprites::init(const uint8_t* src_sprites)
{
    reset();

    if (src_sprites)
    {
        // Convert S16 tiles to a more useable format
        const uint8_t *spr = src_sprites;

        for (uint32_t i = 0; i < SPRITES_LENGTH; i++)
        {
            uint8_t d3 = *spr++;
            uint8_t d2 = *spr++;
            uint8_t d1 = *spr++;
            uint8_t d0 = *spr++;

            sprites[i] = (d0 << 24) | (d1 << 16) | (d2 << 8) | d3;
        }
    }
}

void hwsprites::reset()
{
    // Clear Sprite RAM buffers
    for (uint16_t i = 0; i < SPRITE_RAM_SIZE; i++)
    {
        ram[i] = 0;
        ramBuff[i] = 0;
    }
}

// Clip areas of the screen in wide-screen mode
void hwsprites::set_x_clip(bool on)
{
    // Clip to central 320 width window.
    if (on)
    {
        x1 = config.s16_x_off;
        x2 = x1 + S16_WIDTH;

        if (config.video.hires)
        {
            x1 <<= 1;
            x2 <<= 1;
        }
    }
    // Allow full wide-screen.
    else
    {
        x1 = 0;
        x2 = config.s16_width;
    }
}

uint8_t hwsprites::read(const uint16_t adr)
{
    uint16_t a = adr >> 1;
    if ((adr & 1) == 1)
        return ram[a] & 0xff;
    else
        return ram[a] >> 8;
}

void hwsprites::write(const uint16_t adr, const uint16_t data)
{
    ram[adr >> 1] = data;
}

// Copy back buffer to main ram, ready for blit
void hwsprites::swap()
{
    uint16_t *src = (uint16_t *)ram;
    uint16_t *dst = (uint16_t *)ramBuff;

    // swap the halves of the road RAM
    for (uint16_t i = 0; i < SPRITE_RAM_SIZE; i++)
    {
        uint16_t temp = *src;
        *src++ = *dst;
        *dst++ = temp;
    }
}

static inline void spr_fill(uint16_t* pPixel, const int32_t x, const int32_t dx, int32_t cnt,
                            const int32_t x1, const int32_t x2, const uint16_t val, const int32_t shadow)
{
    int32_t lo, hi;

    if (dx > 0)
    {
        lo = x1 - x;
        hi = x2 - x;
    }
    else
    {
        lo = x - x2 + 1;
        hi = x - x1 + 1;
    }

    if (lo < 0) lo = 0;
    if (hi > cnt) hi = cnt;

    const int32_t n = hi - lo;
    if (n <= 0)
        return;

    uint16_t* p = pPixel + x + lo * dx;

    if (shadow)
    {
        for (int32_t i = 0; i < n; i++)
        {
            *p = static_cast<uint16_t>((*p & 0xfff) + S16_PALETTE_ENTRIES);
            p += dx;
        }
    }
    else if (dx > 0)
    {
        for (int32_t i = 0; i < n; i++)
            *p++ = val;
    }
    else
    {
        for (int32_t i = 0; i < n; i++)
            *p-- = val;
    }
}

static inline bool spr_word(uint16_t* pPixel, const uint32_t pixels, const int32_t rev,
                            int32_t& x, int32_t& xacc, const int32_t dx, const int32_t hzoom,
                            const int32_t color, const int32_t shadow, const int32_t x1, const int32_t x2)
{
    if (pixels == 0u)
    {
        for (int32_t i = 0; i < 8; i++)
        {
            while (xacc < 0x200)
            {
                x += dx;
                xacc += hzoom;
            }
            xacc -= 0x200;
        }
        return false;
    }

    for (int32_t i = 0; i < 8; i++)
    {
        const int32_t shift = rev ? (i << 2) : (28 - (i << 2));
        const int32_t pix = static_cast<int32_t>((pixels >> shift) & 0xf);
        const int32_t xi = x;
        int32_t cnt = 0;

        while (xacc < 0x200)
        {
            x += dx;
            xacc += hzoom;
            cnt++;
        }
        xacc -= 0x200;

        if (cnt > 0 && pix != 0 && pix != 15)
        {
            spr_fill(pPixel, xi, dx, cnt, x1, x2, static_cast<uint16_t>(pix | color),
                     shadow & static_cast<int32_t>(pix == 0xa));
        }
    }

    return rev ? ((pixels & 0x0f000000u) == 0x0f000000u) : ((pixels & 0x000000f0u) == 0x000000f0u);
}

void hwsprites::render(const uint8_t priority)
{
    const uint32_t numbanks = SPRITES_LENGTH / 0x10000;

    for (uint16_t data = 0; data < SPRITE_RAM_SIZE; data += 8) 
    {
        // stop when we hit the end of sprite list
        if ((ramBuff[data+0] & 0x8000) != 0) break;

        uint32_t sprpri  = 1 << ((ramBuff[data+3] >> 12) & 3);
        if (sprpri != priority) continue;

        // if hidden, or top greater than/equal to bottom, or invalid bank, punt
        int16_t hide    = (ramBuff[data+0] & 0x5000);
        int32_t height  = (ramBuff[data+5] >> 8) + 1;       
        if (hide != 0 || height == 0) continue;
        
        int16_t bank    = (ramBuff[data+0] >> 9) & 7;
        int32_t top     = (ramBuff[data+0] & 0x1ff) - 0x100;
        uint32_t addr    = ramBuff[data+1];
        int32_t pitch  = ((ramBuff[data+2] >> 1) | ((ramBuff[data+4] & 0x1000) << 3)) >> 8;
        int32_t xpos    =  ramBuff[data+6]; // moved from original structure to accomodate widescreen
        uint8_t shadow  = (ramBuff[data+3] >> 14) & 1;
        int32_t vzoom    = ramBuff[data+3] & 0x7ff;
        int32_t ydelta = ((ramBuff[data+4] & 0x8000) != 0) ? 1 : -1;
        int32_t flip   = (~ramBuff[data+4] >> 14) & 1;
        int32_t xdelta = ((ramBuff[data+4] & 0x2000) != 0) ? 1 : -1;
        int32_t hzoom    = ramBuff[data+4] & 0x7ff;     
        int32_t color   = COLOR_BASE + ((ramBuff[data+5] & 0x7f) << 4);
        int32_t x, y, ytarget, yacc = 0;
            
        // adjust X coordinate
        // note: the threshhold below is a guess. If it is too high, rachero will draw garbage
        // If it is too low, smgp won't draw the bottom part of the road
        if (xpos < 0x80 && xdelta < 0)
            xpos += 0x200;
        xpos -= 0xbe;

        // initialize the end address to the start address
        ramBuff[data+7] = addr;

        // clamp to within the memory region size
        if (numbanks)
            bank %= numbanks;

        const uint32_t* spritedata = sprites + 0x10000 * bank;

        // clamp to a maximum of 8x (not 100% confirmed)
        if (vzoom < 0x40) vzoom = 0x40;
        if (hzoom < 0x40) hzoom = 0x40;

        // loop from top to bottom
        ytarget = top + ydelta * height;

        // Adjust for widescreen mode
        xpos += config.s16_x_off;

        // Adjust for hi-res mode
        if (config.video.hires)
        {
            xpos <<= 1;
            top <<= 1;
            ytarget <<= 1;
            hzoom >>= 1;
            vzoom >>= 1;
        }

        const int32_t width = config.s16_width;
        const int32_t scr_h = config.s16_height;
        const int32_t clip1 = x1;
        const int32_t clip2 = x2;
        const int32_t bound_lo = (clip1 > 0) ? clip1 : 0;
        const int32_t bound_hi = (clip2 < width) ? clip2 : width;
        if (bound_lo >= bound_hi) continue;
        if (xdelta > 0)
        {
            if (xpos >= bound_hi) continue;
        }
        else
        {
            if (xpos < bound_lo) continue;
        }
        if (ydelta > 0)
        {
            if (top >= scr_h || ytarget <= 0) continue;
        }
        else
        {
            if (top < 0 || ytarget >= scr_h) continue;
        }

        for (y = top; y != ytarget; y += ydelta)
        {
            if (ydelta > 0)
            {
                if (y >= scr_h) break;
            }
            else
            {
                if (y < 0) break;
            }

            if (y >= 0 && y < scr_h)
            {
                uint16_t* pPixel = &video.pixels[y * width];
                int32_t xacc = 0;

                if (flip == 0)
                {
                    uint16_t saddr = static_cast<uint16_t>(addr - 1);

                    for (x = xpos; (xdelta > 0 && x < bound_hi) || (xdelta < 0 && x >= bound_lo); )
                    {
                        saddr = static_cast<uint16_t>(saddr + 1);

                        if (spr_word(pPixel, spritedata[saddr], 0, x, xacc, xdelta, hzoom,
                                     color, shadow, clip1, clip2))
                            break;
                    }
                    ramBuff[data+7] = saddr;
                }
                else
                {
                    uint16_t saddr = static_cast<uint16_t>(addr + 1);

                    for (x = xpos; (xdelta > 0 && x < bound_hi) || (xdelta < 0 && x >= bound_lo); )
                    {
                        saddr = static_cast<uint16_t>(saddr - 1);

                        if (spr_word(pPixel, spritedata[saddr], 1, x, xacc, xdelta, hzoom,
                                     color, shadow, clip1, clip2))
                            break;
                    }
                    ramBuff[data+7] = saddr;
                }
            }
            // accumulate zoom factors; if we carry into the high bit, skip an extra row
            yacc += vzoom; 
            addr += pitch * (yacc >> 9);
            yacc &= 0x1ff;
        }
    }
}