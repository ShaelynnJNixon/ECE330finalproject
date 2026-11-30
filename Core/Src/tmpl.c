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
#include <stdint.h>

// forward declarations
static void poll_switches ( void );
void adc_init(void);

static void poll_potentiometers ( void );
static unsigned short read_adc_channel(unsigned int channel);

static void state_start(void);
static void state_p1_place(void);
static void state_p2_place(void);
static void state_p1_turn(void);
static void state_p2_turn(void);
static void state_result(void);

static bool confirm_pressed(void);
static unsigned int count_hits(const player *p);
static bool take_shot(unsigned int shooter, unsigned int target);
static void draw_player_map(unsigned int player_index, enum map_type_e type);
static unsigned char segment_state(unsigned char value, unsigned char mask,
                                   bool should_dim, bool should_blink);
static bool action_done;

static bool confirm_raw_last;
static bool confirm_stable;
static uint32_t confirm_last_change_ms;
static bool pc11_raw_last;
static bool pc11_stable;
static uint32_t pc11_last_change_ms;
static bool cursor_vertical = true; /* start vertical; each PC11 tap toggles it */
static unsigned char cursor_row;
static unsigned char cursor_col;
static unsigned char ships_placed[PLAYER_QUANTITY] = {0};
static unsigned char winner = PLAYER_QUANTITY;

static fn_state _pfn_states[] = {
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
	bool pc10;             // logical confirm pressed: PC10 active-low or B1 active-high
	bool pc11;             // true while the active-low PC11 orientation button is pressed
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
				.horizontal = {{ 0 }},
				.vertical   = {{ 0 }},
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
				.horizontal = {{ 0 }},
				.vertical   = {{ 0 }},
			},

			// player B's shot map is empty when the game starts
			[SHOT] =
			{
				.horizontal = {{ 0 }},
				.vertical   = {{ 0 }},
			}
		},
	},
};

static bool confirm_pressed(void)
{
    const uint32_t debounce_ms = 25U;
    bool raw = device_state.pc10;
    uint32_t now = HAL_GetTick();

    if (raw != confirm_raw_last)
    {
        confirm_raw_last = raw;
        confirm_last_change_ms = now;
    }

    if ((uint32_t)(now - confirm_last_change_ms) >= debounce_ms &&
        confirm_stable != confirm_raw_last)
    {
        confirm_stable = confirm_raw_last;
        return confirm_stable; /* one event on a debounced press */
    }

    return false;
}

static void update_orientation(void)
{
    const uint32_t debounce_ms = 25U;
    bool raw = device_state.pc11; /* logical pressed state; PC11 is active-low */
    uint32_t now = HAL_GetTick();

    if (raw != pc11_raw_last)
    {
        pc11_raw_last = raw;
        pc11_last_change_ms = now;
    }

    if ((uint32_t)(now - pc11_last_change_ms) >= debounce_ms &&
        pc11_stable != pc11_raw_last)
    {
        pc11_stable = pc11_raw_last;
        if (pc11_stable)
            cursor_vertical = !cursor_vertical;
    }
}

static unsigned char *selected_cell(player *p, enum map_type_e type)
{
    if (cursor_vertical)
    {
        cursor_row = device_state._pa[1] * 2U / 4096U;
        cursor_col = device_state._pa[0] * 16U / 4096U;

        if (cursor_row > 1U)  cursor_row = 1U;
        if (cursor_col > 15U) cursor_col = 15U;

        return &p->maps[type].vertical[cursor_row][cursor_col];
    }

    cursor_row = device_state._pa[1] * 3U / 4096U;
    cursor_col = device_state._pa[0] * 8U / 4096U;

    if (cursor_row > 2U) cursor_row = 2U;
    if (cursor_col > 7U) cursor_col = 7U;

    return &p->maps[type].horizontal[cursor_row][cursor_col];
}

static bool place_next_ship(unsigned int player_index)
{
    static const unsigned char lengths[5] = {1, 1, 1, 2, 2};

    if (ships_placed[player_index] >= 5U)
        return false;

    (void)selected_cell(&players[player_index], SHIP);

    unsigned int length = lengths[ships_placed[player_index]];

    for (unsigned int offset = 0; offset < length; ++offset)
    {
        unsigned int col = cursor_col + offset;

        if (cursor_vertical)
        {
            if (col >= 16U ||
                players[player_index].maps[SHIP].vertical[cursor_row][col] != STILL)
                return false;
        }
        else
        {
            if (col >= 8U ||
                players[player_index].maps[SHIP].horizontal[cursor_row][col] != STILL)
                return false;
        }
    }

    for (unsigned int offset = 0; offset < length; ++offset)
    {
        if (cursor_vertical)
            players[player_index].maps[SHIP].vertical[cursor_row][cursor_col + offset] = HIT;
        else
            players[player_index].maps[SHIP].horizontal[cursor_row][cursor_col + offset] = HIT;
    }

    players[player_index].boats += length;
    ++ships_placed[player_index];
    return true;
}

static unsigned int count_hits(const player *p)
{
    unsigned int hits = 0;

    for (unsigned int r = 0; r < 3; ++r)
        for (unsigned int c = 0; c < 8; ++c)
            hits += p->maps[SHOT].horizontal[r][c] == HIT;

    for (unsigned int r = 0; r < 2; ++r)
        for (unsigned int c = 0; c < 16; ++c)
            hits += p->maps[SHOT].vertical[r][c] == HIT;

    return hits;
}

static bool take_shot(unsigned int shooter, unsigned int target)
{
    unsigned char *ship = selected_cell(&players[target], SHIP);
    unsigned char *shot = selected_cell(&players[shooter], SHOT);

    if (*shot == HIT || *shot == MISS)
        return false;

    *shot = (*ship == HIT) ? HIT : MISS;
    return true;
}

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
		uint16_t pins = (uint16_t)GPIOC->IDR;

	    device_state.sw   = pins;                       // PC0–PC15
	    /* PC10 and PC11 switches are active-low; B1 (PA0) is active-high. */
	    device_state.pc10 = ((pins & (1U << 10)) == 0U) ||
	                        (HAL_GPIO_ReadPin(B1_GPIO_Port, B1_Pin) == GPIO_PIN_SET);
	    device_state.pc11 = (pins & (1U << 11)) == 0U;
	    update_orientation();

	// done
	return;
}

static void poll_potentiometers ( void )
{

	// todo: iterate through each potentiometer and store the value in the corresponding index of device_state._pa
	//
		device_state._pa[0] = read_adc_channel(1); // PA1
	    device_state._pa[1] = read_adc_channel(2); // PA2
	    device_state._pa[2] = read_adc_channel(3); // PA3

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

extern void draw_board(map board)
{
    unsigned char digit_segments[8] = {0};
    bool should_dim = (device_state.time % 10U) < 5U;
    bool should_blink = ((device_state.time / 250U) % 2U) == 0U;

    for (unsigned int digit = 0; digit < 8U; ++digit)
    {
        digit_segments[digit] |= segment_state(board.horizontal[0][digit], SEG7_TOP, should_dim, should_blink);
        digit_segments[digit] |= segment_state(board.horizontal[1][digit], SEG7_MIDDLE, should_dim, should_blink);
        digit_segments[digit] |= segment_state(board.horizontal[2][digit], SEG7_BOTTOM, should_dim, should_blink);


        digit_segments[digit] |= segment_state(board.vertical[0][2U * digit], SEG7_TOP_LEFT, should_dim, should_blink);
        digit_segments[digit] |= segment_state(board.vertical[0][2U * digit + 1U], SEG7_TOP_RIGHT, should_dim, should_blink);
        digit_segments[digit] |= segment_state(board.vertical[1][2U * digit], SEG7_BOTTOM_LEFT, should_dim, should_blink);
        digit_segments[digit] |= segment_state(board.vertical[1][2U * digit + 1U], SEG7_BOTTOM_RIGHT, should_dim, should_blink);
    }


    for (unsigned int digit = 0; digit < 8U; ++digit)
    {
        GPIOE->ODR = (0xFF00U | digit_segments[digit]) & ~(1U << (15U - digit));
        GPIOE->ODR |= 0xFF00U;
    }
}

static unsigned char segment_state(unsigned char value, unsigned char mask,
                                   bool should_dim, bool should_blink)
{
    switch (value)
    {
    case HIT:    return mask;
    case MISS:   return should_dim ? mask : 0U;
    case CURSOR: return should_blink ? mask : 0U;
    case STILL:
    default:     return 0U;
    }
}

static void draw_player_map(unsigned int player_index, enum map_type_e type)
{
    player display_player = players[player_index];
    unsigned char *cursor = selected_cell(&display_player, type);

    /* Display a blinking cursor without changing the saved game map. */
    if (*cursor == STILL)
        *cursor = CURSOR;

    draw_board(display_player.maps[type]);
}
extern void game_logic(void)
{
    static int state = STATE_START;

    action_done = false;
    _pfn_states[state]();

    switch (state)
    {
    case STATE_START:
        if (action_done)
            state = STATE_P1_PLACE;
        break;

        case STATE_P1_PLACE:
            if (ships_placed[PLAYER_A] == 5U)
                state = STATE_P2_PLACE;
            break;

        case STATE_P2_PLACE:
            if (ships_placed[PLAYER_B] == 5U)
                state = STATE_P1_TURN;
            break;

        case STATE_P1_TURN:
            if (winner == PLAYER_A)
                state = STATE_RESULT;
            else if (action_done)
                state = STATE_P2_TURN;
            break;

        case STATE_P2_TURN:
            if (winner == PLAYER_B)
                state = STATE_RESULT;
            else if (action_done)
                state = STATE_P1_TURN;
            break;

        case STATE_RESULT:
            break;

        default:
            state = STATE_START;
            break;
    }
}

void state_start ( void ) 
{
	if (confirm_pressed())
	{
		stop_marquee();
		action_done = true;
	}
}

void state_p1_place(void)
{
    if (confirm_pressed() && place_next_ship(PLAYER_A))
        action_done = true;

    draw_player_map(PLAYER_A, SHIP);
}

void state_p2_place(void)
{
    if (confirm_pressed() && place_next_ship(PLAYER_B))
        action_done = true;

    draw_player_map(PLAYER_B, SHIP);
}

void state_p1_turn ( void ) 
{

	// todo
	//
    if (confirm_pressed() && take_shot(PLAYER_A, PLAYER_B))
    {
        action_done = true;
        if (count_hits(&players[PLAYER_A]) >= 7U)
            winner = PLAYER_A;
    }

    draw_player_map(PLAYER_A, SHOT);
    return;

	// done

}

void state_p2_turn ( void ) 
{

	 if (confirm_pressed() && take_shot(PLAYER_B, PLAYER_A))
	    {
	        action_done = true;
	        if (count_hits(&players[PLAYER_B]) >= 7U)
	            winner = PLAYER_B;
	    }

	    draw_player_map(PLAYER_B, SHOT);
	    HAL_Delay(5);

	    return;
}

void state_result ( void ) 
{

	 stop_marquee();

	 if (winner = player1)

	    if (confirm_pressed())
	    {
	        /* Clear maps and scores before starting a new game. */
	        for (unsigned int p = 0; p < PLAYER_QUANTITY; ++p)
	        {
	            players[p].boats = 0;
	            ships_placed[p] = 0;

	            for (unsigned int r = 0; r < 3; ++r)
	                for (unsigned int c = 0; c < 8; ++c)
	                {
	                    players[p].maps[SHIP].horizontal[r][c] = STILL;
	                    players[p].maps[SHOT].horizontal[r][c] = STILL;
	                }

	            for (unsigned int r = 0; r < 2; ++r)
	                for (unsigned int c = 0; c < 16; ++c)
	                {
	                    players[p].maps[SHIP].vertical[r][c] = STILL;
	                    players[p].maps[SHOT].vertical[r][c] = STILL;
	                }
	        }

	        winner = PLAYER_QUANTITY;  // no winner yet
	    }

	    return;
}

void adc_init(void)
{
    // MX_GPIO_Init() should already have enabled GPIOA's clock.
    // Set PA1, PA2, PA3 to analog mode (MODER = 11).
    GPIOA->MODER &= ~(0x3FU << 2);
    GPIOA->MODER |=  (0x3FU << 2);

    // No pull-up or pull-down on PA1, PA2, PA3.
    GPIOA->PUPDR &= ~(0x3FU << 2);

    // Enable ADC1's clock.
    RCC->APB2ENR |= (1U << 8);

    // Set channels 1, 2, 3 sample times to 15 ADC cycles (001).
    ADC1->SMPR2 &= ~((7U << 3) | (7U << 6) | (7U << 9));
    ADC1->SMPR2 |=  ((1U << 3) | (1U << 6) | (1U << 9));

    // One conversion per start; right-aligned data; enable ADC1.
    ADC1->CR1 = 0;
    ADC1->CR2 = 0;
    ADC1->CR2 |= 1U; // ADON
}

static unsigned short read_adc_channel(unsigned int channel)
{
    ADC1->SQR1 &= ~(0xFU << 20); // Sequence length = 1 conversion
    ADC1->SQR3 = channel;        // Select channel 1, 2, or 3
    ADC1->CR2 |= (1U << 30);    // Start conversion

    while ((ADC1->SR & (1U << 1)) == 0U) {
        // Wait for conversion to finish (EOC)
    }

    return (unsigned short)(ADC1->DR & 0x0FFFU); // 0–4095
}

