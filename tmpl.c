/** !
 * Battleship implementation
 *
 * @file battleship.c
 *
 * @author Jacob Smith
 *
 * How it plugs in:
 *   main(), once   : input_init();
 *   main loop      : input_poll(); game_logic();
 *   SysTick (1 ms) : timer_step();   (draws the board AND scrolls messages)
 *
 * Controls:
 *   pot PA1  -> cursor column      pot PA2 -> cursor row
 *   PC11     -> switch the cursor between - (horizontal) and | (vertical) segments
 *   PC10     -> start / place boat / fire / play again
 */

// headers
#include "tmpl.h"

// ---------------------------------------------------------------------------
// board configuration -- check these against your board and earlier labs
// ---------------------------------------------------------------------------
#define SWITCH_PORT        GPIOD     // port the 16 slide switches are wired to
#define BUTTON_PORT        GPIOC     // PC10 / PC11
#define BUTTON_ACTIVE_LOW  1         // 1 if IDR reads 0 while a button is held
#define POT_COL            0         // _pa index that moves the cursor left/right (PA1)
#define POT_ROW            1         // _pa index that moves the cursor up/down   (PA2)
#define ADC_FULL_SCALE     4096      // 12-bit ADC
#define BUTTON_SAMPLE_MS   20        // sample buttons this often (longer than switch bounce)
#define BLINK_MS           250       // cursor on/off time
#define DIGITS             8
#define SCROLL_MS          250       // time each character takes to scroll one digit

// forward declarations
static void poll_switches ( void );
static void poll_buttons ( void );
static void poll_potentiometers ( void );
static void show_message ( const char *p_message, bool forever );
static void draw_text_digit ( unsigned int digit );
static void write_digit ( unsigned int digit, unsigned char bits );
static void update_cursor ( void );
static void build_view ( player *p_player, bool show_ships );
static bool place_boat ( player *p_player, int size );
static void place ( enum player_e who, const char *p_prompt );
static void take_turn ( enum player_e shooter, const char *p_prompt );
static void draw_digit ( unsigned int digit );
static unsigned char *map_cell ( map *p_map, bool vertical, int row, int col );

// The original declared these as  static fn_state *state_start;  which makes
// them NULL function *pointers*, not functions. That does not compile in the
// table below, and would crash if it did. Declaring them with the function
// type itself makes them real functions.
static fn_state state_start;
static fn_state state_p1_place;
static fn_state state_p2_place;
static fn_state state_p1_turn;
static fn_state state_p2_turn;
static fn_state state_result;

// data
static fn_state *const _pfn_states[STATE_QUANTITY] =
{
	[STATE_START]    = state_start,
	[STATE_P1_PLACE] = state_p1_place,
	[STATE_P2_PLACE] = state_p2_place,
	[STATE_P1_TURN]  = state_p1_turn,
	[STATE_P2_TURN]  = state_p2_turn,
	[STATE_RESULT]   = state_result,
};

struct
{
	unsigned short sw;           // the switches (16 switches -> 16 bits -> short)
	unsigned short ld;           // the led's (16 leds -> 16 bits -> short)
	bool pc10;                   // true IF PC10 is down ELSE false
	bool pc11;                   // true IF PC11 is down ELSE false
	bool pc10_pressed;           // true for ONE pass of the main loop when PC10 goes down
	bool pc11_pressed;           // true for ONE pass of the main loop when PC11 goes down
	unsigned short _pa[3];       // raw potentiometer values (3 potentiometers -> 3 values -> array of 3 shorts)
	volatile unsigned int time;  // ms since the board started (incremented by SysTick, so volatile)
}
device_state =
{
	.sw   = 0,
	.ld   = 0,
	.pc10 = false,
	.pc11 = false,
	._pa  =
	{
		0, // <- PA1
		0, // <- PA2
		0, // <- PA3
	},
};

// player data (cleared at the start of every game by state_start)
player players[PLAYER_QUANTITY];

// game data that is not per player
static struct
{
	int  row, col;      // cursor position on the selected map
	bool vertical;      // true -> cursor is on the vertical map
	int  cursor_len;    // 1 for single boats / shots, 2 while placing double boats
	int  placed;        // boats placed so far by the current player
	bool entering;      // true on the first pass through a state
	bool done;          // the current state has finished its job
	int  winner;        // PLAYER_A or PLAYER_B once someone has won
	const char *p_last; // "HIT" or "MISS" from the previous shot, or NULL
} game;

// what the display shows: a map of STILL / MISS / HIT / CURSOR, built by the
// game in the main loop and drawn one digit at a time by timer_step
static map view;

// marquee message
static char         message_buffer[48];
static const char  *p_message       = NULL;
static unsigned int message_start   = 0;
static unsigned int message_until   = 0;
static bool         message_forever = false;

// ---------------------------------------------------------------------------
// input
// ---------------------------------------------------------------------------
void input_poll ( void )
{

	// poll the switches
	poll_switches();

	// poll the buttons (with debouncing and press detection)
	poll_buttons();

	// poll the potentiometers
	poll_potentiometers();

	// done
	return;
}

static void poll_switches ( void )
{

	// store the state of the switches in device_state.sw
	device_state.sw = (unsigned short) SWITCH_PORT->IDR;

	// done
	return;
}

static void poll_buttons ( void )
{

	// static data
	static unsigned int last_sample = 0;

	// a press only counts for the single pass where it is first seen
	device_state.pc10_pressed = false;
	device_state.pc11_pressed = false;

	// Sampling slower than the contacts bounce gives clean edges. Without this,
	// one press can register several times and place two boats at once.
	if ( device_state.time - last_sample < BUTTON_SAMPLE_MS )
		return;
	last_sample = device_state.time;

	// read the pins
	bool was10 = device_state.pc10;
	bool was11 = device_state.pc11;
	bool raw10 = (BUTTON_PORT->IDR & (1u << 10)) != 0;
	bool raw11 = (BUTTON_PORT->IDR & (1u << 11)) != 0;

	device_state.pc10 = BUTTON_ACTIVE_LOW ? !raw10 : raw10;
	device_state.pc11 = BUTTON_ACTIVE_LOW ? !raw11 : raw11;

	// up -> down is a press
	device_state.pc10_pressed = device_state.pc10 && !was10;
	device_state.pc11_pressed = device_state.pc11 && !was11;

	// done
	return;
}

// Set up ADC1 for the three pots with plain register writes. HAL_ADC is
// disabled in stm32f4xx_hal_conf.h, so CubeMX generates no ADC setup.
// Call once from main() before the main loop. Skip it only if main.c already
// sets up ADC1 by hand.
void input_init ( void )
{

	// clock PORTA and make PA1, PA2, PA3 analog inputs (MODER = 11)
	RCC->AHB1ENR |= RCC_AHB1ENR_GPIOAEN;
	GPIOA->MODER |= (3u << (1 * 2)) | (3u << (2 * 2)) | (3u << (3 * 2));

	// clock ADC1
	RCC->APB2ENR |= RCC_APB2ENR_ADC1EN;

	// ADC clock = PCLK2 / 4. At 84 MHz PCLK2, /2 (the reset value) would give
	// 42 MHz, over the 36 MHz maximum.
	ADC123_COMMON->CCR = (ADC123_COMMON->CCR & ~ADC_CCR_ADCPRE) | ADC_CCR_ADCPRE_0;

	// 84-cycle sample time on channels 1-3 (steadier readings from the pots)
	ADC1->SMPR2 |= (4u << (1 * 3)) | (4u << (2 * 3)) | (4u << (3 * 3));

	// 12-bit, one conversion per start (reset defaults), then switch on
	ADC1->CR2 |= ADC_CR2_ADON;

	// done
	return;
}

static void poll_potentiometers ( void )
{

	// PA1, PA2, PA3 are ADC1 channels 1, 2, 3 on the STM32F407.
	static const unsigned char channels[3] = { 1, 2, 3 };

	// iterate through each potentiometer
	for (size_t i = 0; i < 3; i++)
	{

		// select the channel and start one conversion
		ADC1->SQR3 = channels[i];
		ADC1->CR2 |= ADC_CR2_SWSTART;

		// Wait for the conversion to finish. The time limit means a missing
		// input_init() leaves the pots stuck instead of freezing the board.
		unsigned int timeout = 100000;
		while ( !(ADC1->SR & ADC_SR_EOC) && --timeout );
		if ( timeout == 0 )
			continue;

		// store the value (reading DR also clears EOC)
		device_state._pa[i] = (unsigned short) ADC1->DR;
	}

	// done
	return;
}

// ---------------------------------------------------------------------------
// display
// ---------------------------------------------------------------------------
void timer_step ( void )
{

	// increment the time
	device_state.time++;

	// Draw ONE digit per millisecond, so each digit stays lit for a full ms.
	// The original lit all 8 in a loop and blanked each one immediately,
	// leaving every digit on for only a few clock cycles (very dim).
	// While a message is up, scroll it; otherwise draw the board.
	if ( current_message() != NULL )
		draw_text_digit(device_state.time % DIGITS);
	else
		draw_digit(device_state.time % DIGITS);

	// done
	return;
}

// does a segment in this state light up right now?
static bool segment_lit ( unsigned char state, bool dim_on, bool blink_on )
{
	switch ( state )
	{
		case HIT:    return true;
		case MISS:   return dim_on;
		case CURSOR: return blink_on;
		default:     return false;
	}
}

static void draw_digit ( unsigned int i )
{

	// One frame = all 8 digits = 8 ms. A miss is lit on every other frame,
	// giving 50% brightness. The original used time % 5 (20%), and because
	// each digit is only drawn every 8th ms, some digits would never show
	// a miss at all.
	unsigned int frame    = device_state.time / DIGITS;
	bool         dim_on   = (frame % 2 == 0);
	bool         blink_on = ((device_state.time / BLINK_MS) % 2 == 0);
	unsigned char bits    = 0;

	// horizontal segments
	if ( segment_lit(view.horizontal[0][i], dim_on, blink_on) ) bits |= SEG7_TOP;
	if ( segment_lit(view.horizontal[1][i], dim_on, blink_on) ) bits |= SEG7_MIDDLE;
	if ( segment_lit(view.horizontal[2][i], dim_on, blink_on) ) bits |= SEG7_BOTTOM;

	// vertical segments: even column = left side of the digit, odd = right
	if ( segment_lit(view.vertical[0][2*i],     dim_on, blink_on) ) bits |= SEG7_TOP_LEFT;
	if ( segment_lit(view.vertical[0][2*i + 1], dim_on, blink_on) ) bits |= SEG7_TOP_RIGHT;
	if ( segment_lit(view.vertical[1][2*i],     dim_on, blink_on) ) bits |= SEG7_BOTTOM_LEFT;
	if ( segment_lit(view.vertical[1][2*i + 1], dim_on, blink_on) ) bits |= SEG7_BOTTOM_RIGHT;

	// write it: segments active low in the low byte, digit select active low
	// in the high byte (same wiring as the original code)
	write_digit(i, bits);

	// done
	return;
}

// seven segment font: bit 0 = top (a) ... bit 6 = middle (g), same as seg7_segments_e
static unsigned char seg7_char ( char c )
{
	static const unsigned char digits[10] =
		{ 0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F };
	static const unsigned char letters[26] =
	{
		0x77, 0x7C, 0x39, 0x5E, 0x79, 0x71, 0x3D, 0x76, 0x06, 0x1E, // A-J
		0x75, 0x38, 0x37, 0x54, 0x3F, 0x73, 0x67, 0x50, 0x6D, 0x78, // K-T
		0x3E, 0x1C, 0x2A, 0x76, 0x6E, 0x5B,                         // U-Z
	};

	if ( c >= '0' && c <= '9' ) return digits[c - '0'];
	if ( c >= 'a' && c <= 'z' ) c -= 'a' - 'A';
	if ( c >= 'A' && c <= 'Z' ) return letters[c - 'A'];
	if ( c == '-' )             return SEG7_MIDDLE;
	return 0; // space and anything else -> blank
}

// write one digit's segment pattern (segments and digit select are active low)
static void write_digit ( unsigned int i, unsigned char bits )
{
	GPIOE->ODR = (0xFF00 | (unsigned char) ~bits) & ~(1u << ((7 - i) + 8));
}

// One digit of the scrolling message. The text enters from the right:
// it is treated as 8 blanks, then the message, then wraps around.
static void draw_text_digit ( unsigned int i )
{
	size_t len   = strlen(p_message);
	size_t total = len + DIGITS;
	size_t pos   = ((device_state.time - message_start) / SCROLL_MS + i) % total;
	char   c     = (pos < DIGITS) ? ' ' : p_message[pos - DIGITS];

	write_digit(i, seg7_char(c));
}

// build the view of one player's waters, plus the cursor
static void build_view ( player *p_player, bool show_ships )
{

	// build into a local copy so the display never draws a half-built map
	map next;
	memset(&next, STILL, sizeof next);

	// horizontal segments
	for (int r = 0; r < H_ROWS; r++)
		for (int c = 0; c < H_COLS; c++)
		{
			bool ship = p_player->maps[SHIP].horizontal[r][c];
			bool shot = p_player->maps[SHOT].horizontal[r][c];

			if      ( shot )               next.horizontal[r][c] = ship ? HIT : MISS;
			else if ( show_ships && ship ) next.horizontal[r][c] = HIT;
		}

	// vertical segments
	for (int r = 0; r < V_ROWS; r++)
		for (int c = 0; c < V_COLS; c++)
		{
			bool ship = p_player->maps[SHIP].vertical[r][c];
			bool shot = p_player->maps[SHOT].vertical[r][c];

			if      ( shot )               next.vertical[r][c] = ship ? HIT : MISS;
			else if ( show_ships && ship ) next.vertical[r][c] = HIT;
		}

	// cursor on top (two cells while placing a double boat)
	*map_cell(&next, game.vertical, game.row, game.col) = CURSOR;
	if ( game.cursor_len == 2 )
	{
		int r2 = game.vertical ? game.row + 1 : game.row;
		int c2 = game.vertical ? game.col     : game.col + 1;
		int rows = game.vertical ? V_ROWS : H_ROWS;
		int cols = game.vertical ? V_COLS : H_COLS;

		if ( r2 < rows && c2 < cols )
			*map_cell(&next, game.vertical, r2, c2) = CURSOR;
	}

	// publish it
	view = next;

	// done
	return;
}

// ---------------------------------------------------------------------------
// messages
// ---------------------------------------------------------------------------

// forever == true keeps the message scrolling until another one replaces it;
// otherwise it scrolls across once (PC10 skips it)
static void show_message ( const char *p_text, bool forever )
{
	strncpy(message_buffer, p_text, sizeof message_buffer - 1);
	message_buffer[sizeof message_buffer - 1] = '\0';

	p_message       = message_buffer;
	message_forever = forever;
	message_start   = device_state.time;
	message_until   = message_start + (strlen(message_buffer) + DIGITS) * SCROLL_MS;

	// done
	return;
}

const char *current_message ( void )
{
	if ( p_message == NULL )
		return NULL;

	// timed message has run out
	if ( !message_forever && (int)(device_state.time - message_until) >= 0 )
		p_message = NULL;

	return p_message;
}

// ---------------------------------------------------------------------------
// game helpers
// ---------------------------------------------------------------------------
static unsigned char *map_cell ( map *p_map, bool vertical, int row, int col )
{
	return vertical ? &p_map->vertical[row][col] : &p_map->horizontal[row][col];
}

// PC11 toggles the map; the pots give the position on it
static void update_cursor ( void )
{
	if ( device_state.pc11_pressed )
		game.vertical = !game.vertical;

	int rows = game.vertical ? V_ROWS : H_ROWS;
	int cols = game.vertical ? V_COLS : H_COLS;

	// scale 0..4095 onto 0..cols-1 / 0..rows-1
	game.col = device_state._pa[POT_COL] * cols / ADC_FULL_SCALE;
	game.row = device_state._pa[POT_ROW] * rows / ADC_FULL_SCALE;

	if ( game.col >= cols ) game.col = cols - 1;
	if ( game.row >= rows ) game.row = rows - 1;

	// done
	return;
}

// Double boats run along the map: a horizontal one takes this segment and the
// one on the next digit; a vertical one takes the upper and lower segment on
// the same side of a digit. Returns false if it does not fit or overlaps.
static bool place_boat ( player *p_player, int size )
{
	int r2 = game.row, c2 = game.col;
	int rows = game.vertical ? V_ROWS : H_ROWS;
	int cols = game.vertical ? V_COLS : H_COLS;

	if ( size == 2 )
	{
		if ( game.vertical ) r2++;
		else                 c2++;
	}

	if ( r2 >= rows || c2 >= cols )
		return false;

	unsigned char *p_a = map_cell(&p_player->maps[SHIP], game.vertical, game.row, game.col);
	unsigned char *p_b = map_cell(&p_player->maps[SHIP], game.vertical, r2, c2);

	if ( *p_a || *p_b )
		return false;

	*p_a = 1;
	*p_b = 1;

	return true;
}

// shared body of the two placement states
static void place ( enum player_e who, const char *p_prompt )
{
	player *p_player = &players[who];

	// on entry
	if ( game.entering )
	{
		game.placed = 0;
		game.done   = false;
		show_message(p_prompt, false);
	}

	// singles first, then doubles
	int size = (game.placed < BOAT_SINGLES) ? 1 : 2;
	game.cursor_len = size;

	// move the cursor and draw this player's own boats
	update_cursor();
	build_view(p_player, true);

	// place a boat
	if ( device_state.pc10_pressed && !game.done )
	{
		if ( place_boat(p_player, size) )
		{
			game.placed++;

			if ( game.placed == BOAT_SINGLES )
				show_message("DOUBLE BOATS", false);

			if ( game.placed == BOAT_QUANTITY )
			{
				p_player->boats = BOAT_SEGMENTS;
				game.done       = true;
			}
		}
		else
			show_message("NO ROOM", false);
	}

	// done
	return;
}

// shared body of the two turn states
static void take_turn ( enum player_e shooter, const char *p_prompt )
{
	player *p_target = &players[shooter == PLAYER_A ? PLAYER_B : PLAYER_A];

	// on entry: announce the last shot's result and whose turn it is
	if ( game.entering )
	{
		game.done       = false;
		game.cursor_len = 1;

		message_buffer[0] = '\0';
		if ( game.p_last != NULL )
		{
			strcpy(message_buffer, game.p_last);
			strcat(message_buffer, "  ");
		}
		strcat(message_buffer, p_prompt);
		show_message(message_buffer, false);
	}

	// aim at the opponent's waters: shots shown, boats hidden
	update_cursor();
	build_view(p_target, false);

	// fire
	if ( device_state.pc10_pressed && !game.done )
	{
		unsigned char *p_shot = map_cell(&p_target->maps[SHOT], game.vertical, game.row, game.col);
		unsigned char *p_ship = map_cell(&p_target->maps[SHIP], game.vertical, game.row, game.col);

		// already shot here: ignore, the player can pick again
		if ( *p_shot )
		{
			show_message("ALREADY SHOT", false);
			return;
		}

		*p_shot = 1;

		if ( *p_ship )
		{
			p_target->boats--;
			game.p_last = "HIT";
		}
		else
			game.p_last = "MISS";

		if ( p_target->boats == 0 )
			game.winner = shooter;

		game.done = true;
	}

	// done
	return;
}

// ---------------------------------------------------------------------------
// state machine
// ---------------------------------------------------------------------------
void game_logic ( void )
{

	// static data
	static int state      = STATE_START;
	static int last_state = -1;

	// note the first pass through each state so it can set itself up
	game.entering = (state != last_state);
	last_state    = state;

	// PC10 during a one-time message skips it, instead of placing a boat or
	// firing while the player cannot see the board
	if ( device_state.pc10_pressed && current_message() != NULL && !message_forever )
	{
		p_message                 = NULL;
		device_state.pc10_pressed = false;
	}

	// update
	_pfn_states[state]();

	// state transition
	switch (state)
	{
		case STATE_START:
			if ( device_state.pc10_pressed )
				state = STATE_P1_PLACE;
			break;

		// player 1 places boats
		case STATE_P1_PLACE:
			if ( game.done )
				state = STATE_P2_PLACE;
			break;

		// player 2 places boats
		case STATE_P2_PLACE:

			// was STATE_P2_PLACE in the template, which never left placement
			if ( game.done )
				state = STATE_P1_TURN;
			break;

		// player 1 takes a shot
		case STATE_P1_TURN:
			if ( game.done && players[PLAYER_B].boats == 0 )
				state = STATE_RESULT;
			else if ( game.done )
				state = STATE_P2_TURN;
			break;

		// player 2 takes a shot
		case STATE_P2_TURN:

			// the template went to STATE_RESULT unconditionally here,
			// ending the game on player 2's first pass
			if ( game.done && players[PLAYER_A].boats == 0 )
				state = STATE_RESULT;
			else if ( game.done )
				state = STATE_P1_TURN;
			break;

		// game over
		case STATE_RESULT:
			if ( device_state.pc10_pressed )
				state = STATE_START;
			break;

		// unknown state -> reset
		default:
			state = STATE_START;
			break;
	}

	// done
	return;
}

static void state_start ( void )
{

	// new game: clear everything
	if ( game.entering )
	{
		memset(players, 0, sizeof players);
		memset(&game, 0, sizeof game);
		game.entering = true;
		memset(&view, STILL, sizeof view);
		show_message("BATTLESHIP  PRESS PC10 TO START", true);
	}

	// done
	return;
}

static void state_p1_place ( void )
{
	place(PLAYER_A, "PLAYER 1 PLACE BOATS");
	return;
}

static void state_p2_place ( void )
{
	place(PLAYER_B, "PLAYER 2 PLACE BOATS");
	return;
}

static void state_p1_turn ( void )
{
	take_turn(PLAYER_A, "PLAYER 1 FIRE");
	return;
}

static void state_p2_turn ( void )
{
	take_turn(PLAYER_B, "PLAYER 2 FIRE");
	return;
}

static void state_result ( void )
{
	if ( game.entering )
	{
		memset(&view, STILL, sizeof view);
		show_message(game.winner == PLAYER_A
			? "PLAYER 1 WINS  PRESS PC10"
			: "PLAYER 2 WINS  PRESS PC10", true);
	}

	// done
	return;
}
