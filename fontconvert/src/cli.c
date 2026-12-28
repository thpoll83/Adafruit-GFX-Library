#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#  ifndef _CRT_SECURE_NO_WARNINGS
#    define _CRT_SECURE_NO_WARNINGS
#  endif
#  define strdup _strdup
#  include "getopt_win.h"
#else
#  include <getopt.h>
   extern char *optarg;
   extern int   optind, opterr, optopt;
#endif

#include <ft2build.h>
#include FT_GLYPH_H

#include "cli.h"
#include "types.h"

// Returns 1 and stores the value when `str` parses completely as a decimal (or
// 0x-prefixed hex) integer, else returns 0 and leaves *out untouched.
int parse_int(const char *str, int *out) {
	int result = 0, consumed = 0;
	if (strncmp("0x", str, 2) == 0) {
		if (sscanf(str, "%x%n", (unsigned int *)&result, &consumed) != 1) return 0;
	} else {
		if (sscanf(str, "%d%n", &result, &consumed) != 1) return 0;
	}
	if (str[consumed] != '\0') return 0;     // trailing garbage, e.g. "12abc"
	*out = result;
	return 1;
}

int to_int(const char *str) {
	// NOTE: `result` is initialised because sscanf leaves it untouched on a parse
	// failure — returning it uninitialised was undefined behaviour for every
	// numeric option (`-sfoo` etc.).  Callers that must reject bad input should
	// use parse_int() instead of relying on the 0 fallback.
	int result = 0;
	if (strncmp("0x", str, 2) == 0)
		sscanf(str, "%x", (unsigned int *)&result);
	else
		sscanf(str, "%d", &result);
	return result;
}

unsigned long to_ulong(const char *str) {
	unsigned long result;
	if (strncmp("0x", str, 2) == 0)
		sscanf(str, "%lx", &result);
	else
		sscanf(str, "%lu", &result);
	return result;
}

void range_swap_if_needed(ch_range *range) {
	if (range->last < range->first) {
		unsigned long swap = range->first;
		range->first = range->last;
		range->last = swap;
	}
}

int range_count(const ch_range *range) {
	return range->last - range->first + 1;
}

void print_usage(char *argv[]) {
	fprintf(stderr,
	        "usage: %s -f FONTFILE [-s SIZE] [-p PIXELS] [-v VARIANT] [-g] [-r H] [-Y YADV] [-X DX] [-W W] [-w WGHT] [-H HINT] [-R]\n"
	        "       %*s [-N] [-I] [-E] [-D MODE] [-e EXPOSURE] [-c CONTRAST] [-o OFFSET|-n OFFSET] [-b BITS]\n"
	        "       %*s [-S \"G[,G]...\" [-F CP] [-C] | RANGES]\n"
	        "       where G = space-separated hex codepoints for one glyph\n",
	        argv[0], (int)strlen(argv[0]), "", (int)strlen(argv[0]), "");
	fprintf(stderr, "  Using FreeType Version %d.%d.%d\n\n", FREETYPE_MAJOR,
	        FREETYPE_MINOR, FREETYPE_PATCH);
	fprintf(stderr, "  options:\n");
	fprintf(stderr,
	        "    -f FILE   Font file to convert (.ttf or .otf)\n");
	fprintf(stderr,
	        "    -s N      Point size for the generated font (default: 12)\n");
	fprintf(stderr,
	        "    -p N      Em size in PIXELS, addressing the raster grid directly\n"
	        "              (0/unset = use -s).  -s is points at a fixed 141 DPI, so\n"
	        "              it only reaches ppem = round(N*141/72) — 12, 14, 16, 18,\n"
	        "              ... — and every ODD ppem is unreachable.  At OLED sizes\n"
	        "              that is a ~14%% jump per step, so the size whose grid-\n"
	        "              fitted cap-height actually fits a fixed layout is often\n"
	        "              not expressible in points at all.  Pairs with -Hauto.\n"
	        "              The emitted symbol is named ..._<N>px<bits>b.\n");
	fprintf(stderr,
	        "    -v NAME   Variant name embedded in the C identifiers to avoid\n"
	        "              name clashes when multiple fonts are included together\n");
	fprintf(stderr,
	        "    -g        Grayscale / color-emoji mode:\n"
	        "                BGRA bitmaps (CBDT/sbix color fonts) are composited\n"
	        "                over black then quantised to 1-bit.\n"
	        "                8-bit gray bitmaps are also quantised to 1-bit.\n"
	        "              The dithering algorithm is selected with -D (default: fs).\n"
	        "              Required for NotoColorEmoji and similar color fonts.\n");
	fprintf(stderr,
	        "    -r N      Render-size override in pixels.  For bitmap-only fonts\n"
	        "              (e.g. NotoColorEmoji) the fixed strike size is used and\n"
	        "              -s is ignored; -r sets the yAdvance height reported in\n"
	        "              the GFXfont struct.  Also used by -W to bound scaling.\n");
	fprintf(stderr,
	        "    -Y N      Override the emitted GFXfont yAdvance, independent of -r\n"
	        "              (0 = use -r/native).  -r sets both the rendered pixel\n"
	        "              size and yAdvance; -Y changes only the emitted yAdvance,\n"
	        "              so a glyph can be drawn at one size but positioned (via\n"
	        "              the consumer's baseline + (yAdvance - base) math) as if\n"
	        "              taller/shorter — e.g. push colour-emoji down to clear a\n"
	        "              clipped top edge without shrinking the glyph.\n");
	fprintf(stderr,
	        "    -X N      Horizontal nudge: add N (may be negative) to every\n"
	        "              non-empty glyph's emitted xOffset.  Re-centres a glyph\n"
	        "              the consumer draws with fixed leading padding (e.g. a\n"
	        "              keycap 2-space emoji prefix that shoves a wide portrait\n"
	        "              glyph off the right edge; -X-12 pulls it back).\n");
	fprintf(stderr,
	        "    -W N      Maximum rendered width in pixels.  When a glyph (after\n"
	        "              any -r height limit) is still wider than N, it is scaled\n"
	        "              down proportionally so width <= N.  Useful for wide\n"
	        "              glyphs like landscape-orientation country flags.\n");
	fprintf(stderr,
	        "    -w N      Variable-font weight: pin the 'wght' axis to N (e.g. 500\n"
	        "              for Medium, 700 for Bold).  Many Noto families ship only\n"
	        "              as variable fonts; without -w FreeType renders the default\n"
	        "              instance (usually Regular/400).  N is clamped to the axis\n"
	        "              range; ignored with a warning for non-variable fonts.\n");
	fprintf(stderr,
	        "    -H MODE   Grid-fitting (hinting) applied before rasterising:\n"
	        "                native    Whatever the face provides — the TrueType\n"
	        "                          bytecode interpreter for a hinted TTF, and\n"
	        "                          NO grid-fitting at all for a font that ships\n"
	        "                          without instructions (default; keeps every\n"
	        "                          previously generated header byte-identical)\n"
	        "                auto      FreeType's autohinter, forced on regardless\n"
	        "                          of what the font carries — grid-fits stems\n"
	        "                          and x-/cap-height in BOTH axes\n"
	        "                none      Raw scaled outline, no grid-fitting\n"
	        "              Use -Hauto for small 1-bit text (roughly <= 20 px em).\n"
	        "              There every stem is 1-2 px wide, so without grid-fitting\n"
	        "              the two edges of one stem round independently and the\n"
	        "              same stem comes out 1 px here and 2 px there, bowls go\n"
	        "              lopsided and crossbars drop out.  Most modern variable\n"
	        "              fonts (Noto Sans among them) ship NO hinting bytecode,\n"
	        "              and FreeType does not silently fall back to its own\n"
	        "              autohinter when the face has even a stub `prep` table —\n"
	        "              so `native` renders such a font completely unhinted.\n");
	fprintf(stderr,
	        "    -R        Turn each glyph 90 degrees clockwise, for the fonts of a\n"
	        "              vertical script (Mongolian), whose letters lie on their\n"
	        "              side.  A glyph gets 1 px on either side and is centred on\n"
	        "              the cursor line; place it with -Y.  Ranges only, not -S.\n");
	fprintf(stderr,
	        "    -D MODE   Dithering algorithm used when -g is active (default: fs):\n"
	        "                fs        Floyd-Steinberg error diffusion — smooth\n"
	        "                          gradients, slight worm-pattern noise\n"
	        "                stucki    Stucki error diffusion — wider kernel,\n"
	        "                          sharper edges on larger glyphs\n"
	        "                bayer     Bayer 4×4 ordered dithering — regular\n"
	        "                          dot pattern, no error propagation\n"
	        "                threshold Hard threshold at 0.5 — no dithering,\n"
	        "                          cleanest edges for high-contrast art\n"
	        "                random    Stochastic dithering — noise-like pattern\n");
	fprintf(stderr,
	        "    -e N      Exposure bias applied before dithering (range -1.0 to\n"
	        "              1.0, default 0.0).  Positive values shift pixels toward\n"
	        "              white (lower effective threshold); negative values shift\n"
	        "              toward black.  Useful to compensate for OLED gamma.\n");
	fprintf(stderr,
	        "    -N        Per-glyph auto-levels (normalize).  Before dithering,\n"
	        "              scale each glyph's gray buffer so its brightest pixel\n"
	        "              maps to white (v /= max), keeping black at 0.  Recovers\n"
	        "              dark-colour emoji (e.g. a dark-red face) that would\n"
	        "              otherwise dither down to a few dots.  Applied first, so\n"
	        "              -G/-c/-e/-D still act on the normalized values.\n");
	fprintf(stderr,
	        "    -c N      Contrast multiplier applied before dithering (default:\n"
	        "              1.0 = unchanged, 0.0 = flat gray, >1.0 = more contrast).\n"
	        "              Stretches gray values around 0.5: output =\n"
	        "              (input - 0.5) * N + 0.5, clamped to [0, 1].  Applied\n"
	        "              after -G and -U, before -e.\n");
	fprintf(stderr,
	        "    -G N      Gamma correction applied before dithering (default: 1.0\n"
	        "              = unchanged).  output = input^(1/N), so N > 1 lifts\n"
	        "              midtones toward white and N < 1 darkens them.  More\n"
	        "              nuanced than -c for distinguishing mid-luminance colours\n"
	        "              (e.g. red vs black) without blowing out whites.\n");
	fprintf(stderr,
	        "    -B N      Saturation boost for color (BGRA) bitmaps only (default:\n"
	        "              0.0 = off, range 0.0-1.0).  Adds N * HSV-saturation to\n"
	        "              the luminance before compositing, lifting fully-saturated\n"
	        "              colours (red, blue, green) away from neutral gray/black.\n"
	        "              Applied during BGRA→gray conversion, before -U/-G/-c/-e.\n");
	fprintf(stderr,
	        "    -U N      Unsharp-mask strength applied before dithering (default:\n"
	        "              0.0 = off).  Subtracts a 3×3 Gaussian blur and adds N\n"
	        "              times the difference back: output = input + N*(input-blur).\n"
	        "              Sharpens stripe edges that bilinear downscaling softens.\n"
	        "              Applied before -G/-c/-e.\n");
	fprintf(stderr,
	        "    -o N      Add N to every codepoint written into the output struct\n"
	        "              (positive offset; overridden by -n).  This is how a whole\n"
	        "              RANGE is relocated into a private-use block — e.g.\n"
	        "              -o0xF0000 -b32 emits latin 0x20-0x7E as 0xF0020-0xF007E,\n"
	        "              so a second face of the SAME characters can coexist with\n"
	        "              the first in one front-to-back font table.  (-F does the\n"
	        "              same job in -S sequence mode.)\n");
	fprintf(stderr,
	        "    -n N      Subtract N from every codepoint written into the output\n"
	        "              struct (takes priority over -o)\n");
	fprintf(stderr,
	        "    -b N      Codepoint width of the emitted GFXfont first/last: 16\n"
	        "              (default) or 32.  Use -b32 for SMP ranges (codepoints\n"
	        "              > 0xFFFF, e.g. emoji at 0x1F600) so the real codepoint is\n"
	        "              written directly — no -n PUA shift needed.  In 16-bit mode\n"
	        "              a codepoint that would exceed 0xFFFF is a hard error\n"
	        "              (catches a forgotten -b32 or a stray offset).\n");
	fprintf(stderr,
	        "    -S \"...\"  Sequence of hex codepoints shaped by HarfBuzz.\n"
	        "              When -S is given, RANGES are ignored.\n"
	        "              Syntax:\n"
	        "                Spaces separate codepoints within one glyph —\n"
	        "                  HarfBuzz handles ZWJ, ligatures, regional-indicator\n"
	        "                  clustering, etc. within each group.\n"
	        "                Commas separate independent glyphs — each comma group\n"
	        "                  is shaped in its own HarfBuzz call.\n"
	        "              e.g. -S \"1F1E9 1F1EA\"                  German flag\n"
	        "                   -S \"1F1E9 1F1EA, 1F1EB 1F1F7\"     DE + FR flags\n"
	        "                   -S \"1F3F3 FE0F 200D 1F308\"         rainbow flag (ZWJ)\n"
	        "                   -S \"1F600, 1F601, 1F602\"           3 separate emoji\n");
	fprintf(stderr,
		        "    -F CP     Base codepoint for the emitted GFXfont in -S (sequence)\n"
		        "              mode: `first` = CP (default 0), `last` = CP + count - 1.\n"
		        "              Use a Private-Use base (e.g. -F0xE000) so the shaped\n"
		        "              glyphs get a stable codepoint range instead of the\n"
		        "              synthetic indices 0..N-1 (which collide with control\n"
		        "              codes such as newline/tab/CR when rendered as text).\n"
		        "              Ignored in range mode.\n");
	fprintf(stderr,
	        "    -C        Composite mode for -S (sequence): composite ALL glyphs of\n"
	        "              each comma-separated group into ONE bitmap using HarfBuzz\n"
	        "              GPOS positions, emitting a single glyph per group.  Use for\n"
	        "              base+mark clusters that should render as one unit, e.g. a\n"
	        "              dotted-circle U+25CC plus an isolated combining mark:\n"
	        "                -S \"25CC 0902, 25CC 093F\" -F0xE100 -C\n"
	        "              The mark is attached to the dotted circle exactly as in the\n"
	        "              Unicode charts.  Mono render path only (no -g).\n");
	fprintf(stderr,
	        "    -O N      Outline thickness in pixels (default: 0 = disabled).\n"
	        "              Morphological dilation: every dark pixel within N pixels\n"
	        "              (Chebyshev distance) of any lit pixel is set lit.  The\n"
	        "              original lit pixels are preserved; the result is a lit\n"
	        "              halo that follows the actual glyph shape rather than its\n"
	        "              bounding box.  Useful for glyphs with fine dark features\n"
	        "              (e.g. thin stripes in country flags) that need thickening\n"
	        "              to remain visible at small display sizes.  Glyph\n"
	        "              dimensions are not changed.  For color (BGRA) glyphs -O\n"
		        "              instead draws an N-pixel border just INSIDE the alpha\n"
		        "              boundary (-O1 = a true 1px outline), which outlines the\n"
		        "              glyph on a dark background and seals the dithering fringe\n"
		        "              on white flags (JP, KR).\n");
	fprintf(stderr,
	        "    -I        Invert the dithered bits inside the alpha mask (colour\n"
	        "              glyphs): bright areas go dark, dark areas light, for an\n"
	        "              outline/icon look.  Transparent background stays dark.\n"
	        "              Pairs with -E and -O.  Note: with -N the glyph is\n"
	        "              brightened first, so -I then hollows it (even, outlined\n"
	        "              look); without -N a dark glyph inverts to a solid fill.\n");
	fprintf(stderr,
	        "    -E        Edge-preserve (colour glyphs): overlay the glyph's\n"
	        "              interior feature edges (gradient of the pre-dither gray)\n"
	        "              onto the dithered bits, forced lit, so eyes/mouth/etc.\n"
	        "              stay crisp instead of dissolving into dither.  Edges are\n"
	        "              kept clear of the alpha boundary so -O remains a clean\n"
	        "              1px outline.  Applied after -I, before -O.\n");
	fprintf(stderr,
	        "    -d        Dump all codepoints (and variant selectors) present in\n"
	        "              the font to stderr, then exit without generating output.\n");
	fprintf(stderr,
	        "    RANGES    One or more first/last codepoint pairs (hex or decimal).\n"
	        "              A single value is treated as the last codepoint with\n"
	        "              first=' '(0x20).  Default range: 0x20–0x7E (printable\n"
	        "              ASCII).  Ignored when -S is given.\n");
	fprintf(stderr, "\n  examples:\n");
	fprintf(stderr,
	        "    # Printable ASCII, monochrome, size 14\n"
	        "    %s -fmy_font.ttf -s14 0x20 0x7e > MyFont14pt.h\n\n", argv[0]);
	fprintf(stderr,
	        "    # Japanese Hiragana, size 15\n"
	        "    %s -fhiragana.otf -s15 -v_Hiragana_ 0x3041 0x309f > Hiragana.h\n\n",
	        argv[0]);
	fprintf(stderr,
	        "    # Korean Hangul Jamo consonants and vowels, size 16\n"
	        "    %s -fjamo.otf -v_Consonants_ -s16 0x1100 0x1112 > Consonants.h\n"
	        "    %s -fjamo.otf -v_Vowels_ -s16 0x1161 0x1169 0x116d 0x116e"
	        " 0x1172 0x1175 > Vowels.h\n\n",
	        argv[0], argv[0]);
	fprintf(stderr,
	        "    # Color emoji (smiley faces), grayscale+dither, max height 50 px\n"
	        "    %s -fNotoColorEmoji.ttf -s20 -g -r50 -v_Emoji_ 0x1f600 0x1f64f"
	        " > Emoji.h\n\n", argv[0]);
	fprintf(stderr,
	        "    # Two flags explicitly comma-separated, scaled to fit 60x36 px\n"
	        "    %s -fNotoColorEmoji.ttf -s20 -g -r36 -W60 -v_Flags_"
	        " -S \"1F1E9 1F1EA, 1F1EB 1F1F7\" > Flags.h\n", argv[0]);
}

int parse_args(int argc, char *argv[], char **fontFileName,
               char **fontVariantName) {
	int opt;
	int offset_used = 0;

	if (argc <= 1)
		return -1;

	while ((opt = getopt(argc, argv, "dgCNIERs:f:v:r:o:n:S:W:w:D:e:c:G:B:U:O:b:F:Y:X:H:p:")) != -1) {
		switch (opt) {
		case 's':
			if (!optarg) { printf("Missing value for argument s!\n"); return -1; }
			s.size = to_int(optarg);
			break;

		case 'r':
			if (!optarg) { printf("Missing value for argument r!\n"); return -1; }
			s.height = to_int(optarg);
			break;

		case 'Y':
			if (!optarg) { printf("Missing value for argument Y!\n"); return -1; }
			s.yadvance = to_int(optarg);
			break;

		case 'X':
			if (!optarg) { printf("Missing value for argument X!\n"); return -1; }
			s.xshift = to_int(optarg);
			break;

		case 'o':
			if (!optarg) { printf("Missing value for argument o!\n"); return -1; }
			// ADD N (as documented). This used to negate, making -o an alias of
			// -n; nothing generated used it, so fixing it changes no existing
			// output. It is what relocates a whole RANGE into a private-use
			// block (the sequence-mode equivalent is -F).
			if (offset_used == 0)
				s.offset = to_int(optarg);
			else
				printf("Ignoring argument o in favor of argument n!\n");
			break;

		case 'n':
			if (!optarg) { printf("Missing value for argument n!\n"); return -1; }
			s.offset = -to_int(optarg);
			offset_used = 1;
			break;

		case 'f':
			if (!optarg) { printf("Missing value for argument f!\n"); return -1; }
			*fontFileName = strdup(optarg);
			break;

		case 'v':
			if (!optarg) { printf("Missing value for argument v!\n"); return -1; }
			*fontVariantName = strdup(optarg);
			break;

		case 'g':
			s.render_mode = 1;
			break;

		case 'C':
			s.composite = 1;
			break;

		case 'N':
			s.normalize = 1;
			break;

		case 'I':
			s.invert = 1;
			break;

		case 'E':
			s.edge_preserve = 1;
			break;

		case 'R':
			s.rotate = 1;
			break;

		case 'd':
			s.dump_codepoints = 1;
			break;

		case 'S':
			if (!optarg) { printf("Missing value for argument S!\n"); return -1; }
			s.sequence = strdup(optarg);
			break;

		case 'F':
			if (!optarg) { printf("Missing value for argument F!\n"); return -1; }
			s.seq_first = to_int(optarg);
			break;

		case 'W':
			if (!optarg) { printf("Missing value for argument W!\n"); return -1; }
			s.max_width = to_int(optarg);
			break;

		case 'w':
			if (!optarg) { printf("Missing value for argument w!\n"); return -1; }
			s.weight = to_int(optarg);
			if (s.weight < 0) s.weight = 0;
			break;

		case 'p':
			if (!optarg) { printf("Missing value for argument p!\n"); return -1; }
			// Checked parse: a silently-0 pixel size would fall back to -s and
			// render at an unexpected size instead of failing.
			if (!parse_int(optarg, &s.pixel_size) || s.pixel_size < 0 ||
			    s.pixel_size > 1024) {
				fprintf(stderr, "Invalid pixel size '%s' (want an integer 0..1024)\n",
				        optarg);
				return -1;
			}
			break;

		case 'H':
			if (!optarg) { printf("Missing value for argument H!\n"); return -1; }
			if (strcmp(optarg, "native") == 0) {
				s.hinting = HINT_NATIVE;
			} else if (strcmp(optarg, "auto") == 0) {
				s.hinting = HINT_AUTO;
			} else if (strcmp(optarg, "none") == 0) {
				s.hinting = HINT_NONE;
			} else {
				fprintf(stderr, "Unknown hinting mode '%s' (use native|auto|none)\n",
				        optarg);
				return -1;
			}
			break;

		case 'D':
			if (!optarg) { printf("Missing value for argument D!\n"); return -1; }
			if (strcmp(optarg, "fs") == 0 || strcmp(optarg, "floyd") == 0) {
				s.dither_mode = DITHER_FLOYD_STEINBERG;
			} else if (strcmp(optarg, "stucki") == 0) {
				s.dither_mode = DITHER_STUCKI;
			} else if (strcmp(optarg, "bayer") == 0) {
				s.dither_mode = DITHER_BAYER;
			} else if (strcmp(optarg, "threshold") == 0) {
				s.dither_mode = DITHER_THRESHOLD;
			} else if (strcmp(optarg, "random") == 0) {
				s.dither_mode = DITHER_RANDOM;
			} else {
				fprintf(stderr, "Unknown dithering mode '%s'. "
				        "Valid options: fs, stucki, bayer, threshold, random\n", optarg);
				return -1;
			}
			break;

		case 'e':
			if (!optarg) { printf("Missing value for argument e!\n"); return -1; }
			s.exposure = strtof(optarg, NULL);
			if (s.exposure < -1.0f) s.exposure = -1.0f;
			if (s.exposure >  1.0f) s.exposure =  1.0f;
			break;

		case 'c':
			if (!optarg) { printf("Missing value for argument c!\n"); return -1; }
			s.contrast = strtof(optarg, NULL);
			if (s.contrast < 0.0f) s.contrast = 0.0f;
			break;

		case 'G':
			if (!optarg) { printf("Missing value for argument G!\n"); return -1; }
			s.gamma_val = strtof(optarg, NULL);
			if (s.gamma_val <= 0.0f) s.gamma_val = 0.01f;
			break;

		case 'B':
			if (!optarg) { printf("Missing value for argument B!\n"); return -1; }
			s.saturation_boost = strtof(optarg, NULL);
			if (s.saturation_boost < 0.0f) s.saturation_boost = 0.0f;
			if (s.saturation_boost > 1.0f) s.saturation_boost = 1.0f;
			break;

		case 'U':
			if (!optarg) { printf("Missing value for argument U!\n"); return -1; }
			s.sharpness = strtof(optarg, NULL);
			if (s.sharpness < 0.0f) s.sharpness = 0.0f;
			break;

		case 'O':
			if (!optarg) { printf("Missing value for argument O!\n"); return -1; }
			s.outline = to_int(optarg);
			if (s.outline < 0) s.outline = 0;
			break;

		case 'b':
			if (!optarg) { printf("Missing value for argument b!\n"); return -1; }
			s.bits = to_int(optarg);
			if (s.bits != 16 && s.bits != 32) {
				fprintf(stderr, "Invalid -b %d: codepoint width must be 16 or 32\n",
				        s.bits);
				return -1;
			}
			break;

		case '?':
			printf("Ignoring unknown option: %c\n", optopt);
			break;

		case ':':
			printf("Missing argument for %c!\n", optopt);
			return -1;
		}
	}

	if (optind < argc) {
		s.num_ranges = argc - optind;

		if (s.num_ranges == 1) {
			s.num_ranges = -2;
		} else if ((s.num_ranges % 2) != 0) {
			fprintf(stderr,
			        "Range end not specified! %d free arguments supplied.\n\n",
			        s.num_ranges);
			return -1;
		}
		s.num_ranges /= 2;
	}

	return 0;
}

void dump_font_info(FT_Face face, const char *fontName) {
	fprintf(stderr, "%s Stats:\n", fontName);
	fprintf(stderr, "Num faces: %lu Num glyphs: %lu Maps: %d\n", face->num_faces,
	        face->num_glyphs, face->num_charmaps);

	FT_UInt32 *selectors = FT_Face_GetVariantSelectors(face);
	if (*selectors != 0) {
		fprintf(stderr, "Selectors:");
		while (*selectors != 0) {
			fprintf(stderr, " 0x%x", *selectors);
			selectors++;
		}
		fprintf(stderr, ";\n");
	}

	fprintf(stderr, "=============================================\n");
	FT_Select_Charmap(face, FT_ENCODING_UNICODE);

	FT_UInt gid;
	FT_ULong codepoint = FT_Get_First_Char(face, &gid);
	while (gid != 0) {
		FT_UInt32 *variants = FT_Face_GetVariantsOfChar(face, codepoint);
		fprintf(stderr, "Codepoint: 0x%lx, gid: %u", codepoint, gid);

		if (*variants != 0) {
			fprintf(stderr, " Variants:");
			while (*variants != 0) {
				fprintf(stderr, " 0x%x", *variants);
				variants++;
			}
			fprintf(stderr, ";");
		}

		fprintf(stderr, "\n");
		codepoint = FT_Get_Next_Char(face, codepoint, &gid);
	}
}
