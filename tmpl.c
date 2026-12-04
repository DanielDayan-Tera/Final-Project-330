/** !
 * Battleship implementation
 *
 * @file battleship.c
 *
 * @author Jacob Smith
 */

// headers
#include "tmpl.h"
#include <stdbool.h>
#include "main.h"
#define MESSAGE_PAD  10    // blank digits before and after the text
#define MESSAGE_MAX  64    // longest string you can store

static unsigned char message[MESSAGE_MAX + 2 * MESSAGE_PAD];
static size_t        message_length = 0;

// forward declarations
static void poll_switches ( void );
static void poll_potentiometers ( void );
static void adc_init ( void );
static int  adc_read ( unsigned int channel );
static void store_message ( const char *p_message );
static unsigned char char_to_segments ( char c );

void state_start    ( void );
static void state_p1_place ( void );
static void state_p2_place ( void );
static void state_p1_turn  ( void );
static void state_p2_turn  ( void );
static void state_result   ( void );

// data
static fn_state *_pfn_states[] =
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
	unsigned short sw;     // the switches (16 switches -> 16 bits -> short)
	unsigned short ld;     // the led's (16 leds -> 16 bits -> short)
	bool pc10;             // true IF PC10 is down ELSE false
	bool pc11;             // true IF PC11 is down ELSE false
	unsigned short _pa[3]; // raw potentiometer values (3 potentiometers -> 3 values -> array of 3 shorts)
	unsigned int time;     // the time (in ms) since the board started (incremented by timer interrupt)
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

// player data 
player players[PLAYER_QUANTITY]  =
{

	// player A's data
	[PLAYER_A] =
	{

		// player A's maps
		.maps =
		{

			// player A's ship map is empty when the game starts
			[SHIP] =
			{
				.horizontal = 
				{ 
					{ STILL, STILL, STILL, STILL, STILL, STILL, STILL, STILL, },
					{ STILL, STILL, STILL, STILL, STILL, STILL, STILL, STILL, },
					{ STILL, STILL, STILL, STILL, STILL, STILL, STILL, STILL, },
				},
				.vertical =
				{
					{ STILL, STILL, STILL, STILL, STILL, STILL, STILL, STILL, STILL, STILL, STILL, STILL, STILL, STILL, STILL, STILL, },
					{ STILL, STILL, STILL, STILL, STILL, STILL, STILL, STILL, STILL, STILL, STILL, STILL, STILL, STILL, STILL, STILL, },
				},
			},

			// player A's shot map is empty when the game starts
			[SHOT] =
			{
				.horizontal = { 0 },
				.vertical   = { 0 },
			}
		}
		
	},

	// Player B's data
	[PLAYER_B] =
	{

		// player B's maps
		.maps =
		{

			// player B's ship map is empty when the game starts
			[SHIP] =
			{
				.horizontal = { 0 },
				.vertical   = { 0 },
			},

			// player B's shot map is empty when the game starts
			[SHOT] =
			{
				.horizontal = { 0 },
				.vertical   = { 0 },
			}
		},
	},
};

extern void input_poll ( void )
{

	// poll the switches
	poll_switches();

	// poll the potentiometers
	poll_potentiometers();

	// todo: poll any other input devices
	//

	// done
	return;
}

static void poll_switches ( void )
{

	// todo: store the state of the switches in device_state.sw
	//

	 GPIOC->MODER |= 0x0;
	 GPIOC->IDR;
	 device_state.sw = (HAL_GPIO_ReadPin(GPIOC, GPIO_PIN_15) == GPIO_PIN_SET) ? 1 : 0;

	// done
	return;
}

static void adc_init ( void )
{

	// clocks for GPIOA and ADC1
	RCC->AHB1ENR |= RCC_AHB1ENR_GPIOAEN;
	RCC->APB2ENR |= RCC_APB2ENR_ADC1EN;

	// PA1, PA2, PA3 -> analog mode (MODER = 11), no pull-up/down
	GPIOA->MODER |=  (3U << (1 * 2)) | (3U << (2 * 2)) | (3U << (3 * 2));
	GPIOA->PUPDR &= ~((3U << (1 * 2)) | (3U << (2 * 2)) | (3U << (3 * 2)));

	// ADC clock = PCLK2 / 4 = 84 MHz / 4 = 21 MHz (max is 36 MHz)
	ADC->CCR = (ADC->CCR & ~ADC_CCR_ADCPRE) | ADC_CCR_ADCPRE_0;

	// 12-bit, single conversion, no scan, right aligned
	ADC1->CR1 = 0;
	ADC1->CR2 = 0;

	// 84-cycle sample time (0b100) on channels 1, 2, 3
	ADC1->SMPR2 = (4U << (1 * 3)) | (4U << (2 * 3)) | (4U << (3 * 3));

	// sequence length = 1 conversion
	ADC1->SQR1 = 0;

	// power on the ADC and give it a moment to stabilize
	ADC1->CR2 |= ADC_CR2_ADON;
	for ( volatile int i = 0; i < 1000; i++ );

	// done
	return;
}

static int adc_read ( unsigned int channel )
{

	// initialized data
	unsigned int timeout = 100000;

	// select the channel and start a conversion
	ADC1->SQR3 = channel;
	ADC1->CR2 |= ADC_CR2_SWSTART;

	// wait for end of conversion
	while ( !(ADC1->SR & ADC_SR_EOC) )
		if ( --timeout == 0 )
			return -1;

	// reading DR also clears the EOC flag
	return (int)ADC1->DR;
}

static void poll_potentiometers ( void )
{

	// static data
	static bool initialized = false;

	// set up the ADC the first time through
	if ( !initialized )
	{
		adc_init();
		initialized = true;
	}

	// PA1 -> channel 1, PA2 -> channel 2, PA3 -> channel 3
	for ( int i = 0; i < 3; i++ )
	{
		int value = adc_read( i + 1 );

		if ( value >= 0 )
			device_state._pa[i] = (unsigned short)value;
	}

	// done
	return;
}

extern void timer_step ( void )
{

	// todo: call this function from the SysTick handler
	//

	// increment the time
	device_state.time++;

	// done
	return;
}

extern void draw_board ( map _map )
{

	// initialized data
	unsigned char _board[8] = { 0 };
	bool should_dim   = (device_state.time % 5 == 0 );
	bool should_blink = ( (device_state.time / 250) % 2 == 0 );

	// draw the horizontal segments
	for (size_t i = 0; i < 8; i++)
	{

		// set the top segment based on the horizontal[0] map
		switch(_map.horizontal[0][i])
		{
			case STILL:
				_board[i] |= 0;
				break;
			case HIT:
				_board[i] |= SEG7_TOP;
				break;
			case MISS:
				_board[i] |= should_dim ? SEG7_TOP : 0;
				break;
			case CURSOR:
				_board[i] |= should_blink ? SEG7_TOP : 0;
				break;
		}

		// set the middle segment based on the horizontal[1] map
		switch(_map.horizontal[1][i])
		{
			case STILL:
				_board[i] |= 0;
				break;
			case HIT:
				_board[i] |= SEG7_MIDDLE;
				break;
			case MISS:
				_board[i] |= should_dim ? SEG7_MIDDLE : 0;
				break;
			case CURSOR:
				_board[i] |= should_blink ? SEG7_MIDDLE : 0;
				break;
		}

		// set the bottom segment based on the horizontal[2] map
		switch(_map.horizontal[2][i])
		{
			case STILL:
				_board[i] |= 0;
				break;
			case HIT:
				_board[i] |= SEG7_BOTTOM;
				break;
			case MISS:
				_board[i] |= should_dim ? SEG7_BOTTOM : 0;
				break;
			case CURSOR:
				_board[i] |= should_blink ? SEG7_BOTTOM : 0;
				break;
		}
	}

	// draw the vertical segments
	for (size_t i = 0; i < 8; i++)
	{

		// set the top left segment based on the vertical[0] map
		switch(_map.vertical[0][i])
		{
			case STILL:
				_board[i] |= 0;
				break;
			case HIT:
				_board[i] |= SEG7_TOP_LEFT;
				break;
			case MISS:
				_board[i] |= should_dim ? SEG7_TOP_LEFT : 0;
				break;
			case CURSOR:
				_board[i] |= should_blink ? SEG7_TOP_LEFT : 0;
				break;
		}

		// set the top right segment based on the vertical[0] map
		switch(_map.vertical[0][i])
		{
			case STILL:
				_board[i] |= 0;
				break;
			case HIT:
				_board[i] |= SEG7_TOP_RIGHT;
				break;
			case MISS:
				_board[i] |= should_dim ? SEG7_TOP_RIGHT : 0;
				break;
			case CURSOR:
				_board[i] |= should_blink ? SEG7_TOP_RIGHT : 0;
				break;
		}

		// set the bottom left segment based on the vertical[1] map
		switch(_map.vertical[1][i])
		{
			case STILL:
				_board[i] |= 0;
				break;
			case HIT:
				_board[i] |= SEG7_BOTTOM_LEFT;
				break;
			case MISS:
				_board[i] |= should_dim ? SEG7_BOTTOM_LEFT : 0;
				break;
			case CURSOR:
				_board[i] |= should_blink ? SEG7_BOTTOM_LEFT : 0;
				break;
		}

		// set the bottom right segment based on the vertical[1] map
		switch(_map.vertical[1][i])
		{
			case STILL:
				_board[i] |= 0;
				break;
			case HIT:
				_board[i] |= SEG7_BOTTOM_RIGHT;
				break;
			case MISS:
				_board[i] |= should_dim ? SEG7_BOTTOM_RIGHT : 0;
				break;
			case CURSOR:
				_board[i] |= should_blink ? SEG7_BOTTOM_RIGHT : 0;
				break;
		}
	}

	// write the board array to the seven segment display
	for(int i = 0; i < 8; i++)
		GPIOE->ODR = (0XFF00 | ~_board[i]) & ~(1<<((7-i)+8)),
		GPIOE->ODR |= 0xFF00;

	// done
	return;
}

extern void game_logic ( void )
{

	// static data
	static int state = STATE_START;

	// update
	_pfn_states[state]();

	// state transition
	switch (state)
	{
		case STATE_START:
			if ( device_state.pc10 )
				state = STATE_P1_PLACE;
			break;
		
		// player 1 places boats
		case STATE_P1_PLACE:

			// transition
			if ( 0 ) 
				state = STATE_P2_PLACE;
			
			break;
		
		// player 2 places boats
		case STATE_P2_PLACE:

			// transition
			if ( 0 ) 
				state = STATE_P2_PLACE;

			break;
		
		// player 1 takes a shot
		case STATE_P1_TURN:

			// transition
			if ( 0 ) 
				state = STATE_P2_TURN;
			else if ( 0 )
				state = STATE_RESULT;

			break;
		
		// player 2 takes a shot
		case STATE_P2_TURN:

			// transition
			if ( 0 ) 
				state = STATE_P1_TURN;
			else 
				state = STATE_RESULT;

			break;

		// game over
		case STATE_RESULT:
			if ( device_state.pc10 )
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

static unsigned char char_to_segments ( char c )
{

	switch ( c )
	{
		case 'A': case 'a': return CHAR_A;
		case 'B': case 'b': return CHAR_B;
		case 'C': case 'c': return CHAR_C;
		case 'D': case 'd': return CHAR_D;
		case 'E': case 'e': return CHAR_E;
		case 'F': case 'f': return CHAR_F;
		case 'G': case 'g': return CHAR_G;
		case 'H': case 'h': return CHAR_H;
		case 'I': case 'i': return CHAR_I;
		case 'J': case 'j': return CHAR_J;
		case 'K': case 'k': return CHAR_K;
		case 'L': case 'l': return CHAR_L;
		case 'M': case 'm': return CHAR_M;
		case 'N': case 'n': return CHAR_N;
		case 'O': case 'o': return CHAR_O;
		case 'P': case 'p': return CHAR_P;
		case 'Q': case 'q': return CHAR_Q;
		case 'R': case 'r': return CHAR_R;
		case 'S': case 's': return CHAR_S;
		case 'T': case 't': return CHAR_T;
		case 'U': case 'u': return CHAR_U;
		case 'V': case 'v': return CHAR_V;
		case 'W': case 'w': return CHAR_W;
		case 'X': case 'x': return CHAR_X;
		case 'Y': case 'y': return CHAR_Y;
		case 'Z': case 'z': return CHAR_Z;
		case '-':           return DASH;
		case ' ':           return SPACE;

		// anything without a 7-segment shape shows as blank
		default:            return SPACE;
	}
}

static void store_message ( const char *p_message )
{

	// initialized data
	size_t n = 0;

	// leading blanks so the text scrolls in from the edge
	for ( int i = 0; i < MESSAGE_PAD; i++ )
		message[n++] = SPACE;

	// convert each character of the string
	while ( *p_message != '\0' && n < MESSAGE_PAD + MESSAGE_MAX )
		message[n++] = char_to_segments( *p_message++ );

	// trailing blanks so the text scrolls fully off
	for ( int i = 0; i < MESSAGE_PAD; i++ )
		message[n++] = SPACE;

	// remember how long the message is
	message_length = n;

	// done
	return;
}

static void display_write ( const unsigned char *digits )
{

	for ( int i = 0; i < 8; i++ )
	{
		// turn on digit i with its segments
		GPIOE->ODR = (0xFF00 | digits[i]) & ~(1 << ((7 - i) + 8));

		// hold it briefly so it's visible
		for ( volatile int d = 0; d < 2000; d++ );

		// turn all digits off before moving on
		GPIOE->ODR |= 0xFF00;
	}

	// done
	return;
}

static void play_marquee ( void )
{

	// need at least a full screen of characters
	if ( message_length < 8 )
		return;

	// slide the window one character every 300 ms
	size_t offset = (device_state.time / 300) % (message_length - 7);

	// show 8 characters starting at offset
	display_write( &message[offset] );

	// done
	return;
}


void state_start ( void )
{

	// todo
	//
	GPIOE->MODER = 0x55555555;

	while ( (GPIOC->IDR & (1U << 10)) == 0 )
			play_marquee();

	// tell the state machine the button was pressed
	device_state.pc10 = true;



	// done
	return;
}

static void state_p1_place ( void )
{

	// todo
	//

	// done
	return;
}

static void state_p2_place ( void )
{

	// todo
	//

	// done
	return;
}

static void state_p1_turn ( void )
{

	// todo
	//

	// done
	return;
}

static void state_p2_turn ( void )
{

	// todo
	//

	// done
	return;
}

static void state_result ( void )
{

	// todo
	//

	// done
	return;
}

