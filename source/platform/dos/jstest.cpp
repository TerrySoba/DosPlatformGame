// JSTEST.EXE - shows the raw values read from the gameport.
//
// All four axes are read with an own routine. The game only reads the axes of
// joystick A (see joystick_dos.cpp), its values have a similar but not
// identical scale, because the timing loops differ.

#include "platform/dos/bios_functions.h"

#include <conio.h>
#include <i86.h>
#include <stdint.h>

namespace {

enum TextAttribute
{
    ATTR_DARK_GRAY = 0x08,
    ATTR_GRAY = 0x07,
    ATTR_WHITE = 0x0F,
    ATTR_YELLOW = 0x0E,
    ATTR_LIGHT_RED = 0x0C,
    ATTR_LIGHT_CYAN = 0x0B,
};

// CP437 characters
const char CH_TRACK = (char)0xC4;       // horizontal line
const char CH_TRACK_LEFT = (char)0xC3;  // left end tick
const char CH_TRACK_RIGHT = (char)0xB4; // right end tick
const char CH_MARKER = (char)0xDB;      // full block
const char CH_PRESSED = (char)0xFE;     // small square

const uint8_t LABEL_COLUMN = 6;
const uint8_t BAR_COLUMN = 22;          // column of the left end tick
const uint8_t BAR_WIDTH = 48;           // cells between the end ticks
const uint8_t VALUE_COLUMN = BAR_COLUMN + BAR_WIDTH + 3;
// The bar never scales to a smaller range than this, so the noise of a
// centered stick does not move the marker across the whole bar.
const uint16_t MIN_SCALE_SPAN = 20;

const uint8_t TITLE_ROW = 1;
const uint8_t FIRST_AXIS_ROW = 4;
const uint8_t AXIS_ROW_SPACING = 3;
const uint8_t BUTTONS_ROW = 16;
const uint8_t PORT_ROW = 19;
const uint8_t HELP_ROW = 23;

const uint8_t NUMBER_OF_AXES = 4;

const uint8_t NUMBER_OF_BUTTONS = 4;
const uint8_t BUTTON_SPACING = 6;

// While no axis responded yet, wait this many loop iterations for the axes.
const uint16_t MAX_AXIS_TIMEOUT = 0xFFFF;
// Lower limit of the adaptive timeout, see readGameport().
const uint16_t MIN_AXIS_TIMEOUT = 1024;

uint16_t __far* const s_textBuffer = (uint16_t __far*)MK_FP(0xB800, 0);

struct GameportState
{
    // Loop iterations until the timer bit of each axis (port bits 0-3)
    // dropped to 0. 0 means the axis did not respond within the timeout.
    uint16_t axes[NUMBER_OF_AXES];
    // Port value after the axes were read. Bits 4-7 are the buttons.
    uint8_t portValue;
};

// Reads all four axes and the buttons. Interrupts are disabled while the axes
// are timed. A missing axis keeps the loop running until 'timeout', so the
// caller should keep the timeout small once the range of the axes is known.
GameportState readGameport(uint16_t timeout)
{
    GameportState state;
    for (uint8_t i = 0; i < NUMBER_OF_AXES; ++i)
    {
        state.axes[i] = 0;
    }

    uint8_t pending = 0x0F;

    __asm{cli}
    outp(0x201, 0xFF); // start the axis timers, the value does not matter
    for (uint16_t counter = 1; pending != 0 && counter < timeout; ++counter)
    {
        // Only the rare iteration in which an axis finishes takes longer,
        // so the count stays proportional to the time.
        uint8_t finished = pending & ~inp(0x201);
        if (finished)
        {
            for (uint8_t i = 0; i < NUMBER_OF_AXES; ++i)
            {
                if (finished & (1 << i)) state.axes[i] = counter;
            }
            pending &= ~finished;
        }
    }
    state.portValue = inp(0x201);
    __asm{sti}

    return state;
}

void setTextMode()
{
    union REGS regs;
    regs.w.ax = 0x0003; // 80x25 color text mode, also clears the screen
    int86(0x10, &regs, &regs);
}

void waitForVerticalRetrace()
{
    while (inp(0x3DA) & 8) {}
    while (!(inp(0x3DA) & 8)) {}
}

void putChar(uint8_t row, uint8_t column, char ch, uint8_t attribute)
{
    s_textBuffer[row * 80 + column] = (uint16_t)((attribute << 8) | (uint8_t)ch);
}

void putString(uint8_t row, uint8_t column, const char* str, uint8_t attribute)
{
    while (*str)
    {
        putChar(row, column++, *str++, attribute);
    }
}

// Writes the value right aligned into a field of 'width' characters.
void putNumber(uint8_t row, uint8_t column, uint16_t value, uint8_t width, uint8_t attribute)
{
    for (int8_t i = width - 1; i >= 0; --i)
    {
        char ch = ' ';
        if (value != 0 || i == width - 1)
        {
            ch = (char)('0' + value % 10);
        }
        putChar(row, column + i, ch, attribute);
        value /= 10;
    }
}

// Smallest and largest value an axis reported since the start or the last
// reset. Used to scale the bar, as the raw range depends on the CPU speed.
struct AxisRange
{
    bool valid;
    uint16_t min;
    uint16_t max;

    void reset()
    {
        valid = false;
        min = 0;
        max = 0;
    }

    void update(uint16_t value)
    {
        if (value == 0) return; // axis did not respond
        if (!valid)
        {
            valid = true;
            min = value;
            max = value;
        }
        if (value < min) min = value;
        if (value > max) max = value;
    }
};

void drawAxis(uint8_t row, uint16_t value, const AxisRange& range)
{
    putChar(row, BAR_COLUMN, CH_TRACK_LEFT, ATTR_GRAY);
    for (uint8_t i = 0; i < BAR_WIDTH; ++i)
    {
        putChar(row, BAR_COLUMN + 1 + i, CH_TRACK, ATTR_GRAY);
    }
    putChar(row, BAR_COLUMN + 1 + BAR_WIDTH, CH_TRACK_RIGHT, ATTR_GRAY);

    if (value == 0)
    {
        putString(row, VALUE_COLUMN, " none", ATTR_LIGHT_RED);
    }
    else
    {
        uint32_t low = range.min;
        uint32_t high = range.max;
        if (high - low < MIN_SCALE_SPAN)
        {
            uint32_t middle = (low + high) / 2;
            low = (middle > MIN_SCALE_SPAN / 2) ? middle - MIN_SCALE_SPAN / 2 : 0;
            high = low + MIN_SCALE_SPAN;
        }
        uint8_t position = (uint8_t)((value - low) * (BAR_WIDTH - 1) / (high - low));
        putChar(row, BAR_COLUMN + 1 + position, CH_MARKER, ATTR_YELLOW);
        putNumber(row, VALUE_COLUMN, value, 5, ATTR_WHITE);
    }

    putString(row + 1, BAR_COLUMN + 1, "min", ATTR_DARK_GRAY);
    putNumber(row + 1, BAR_COLUMN + 5, range.min, 5, ATTR_GRAY);
    putString(row + 1, BAR_COLUMN + BAR_WIDTH - 9, "max", ATTR_DARK_GRAY);
    putNumber(row + 1, BAR_COLUMN + BAR_WIDTH - 5, range.max, 5, ATTR_GRAY);
}

void drawButtons(uint8_t portValue)
{
    for (uint8_t i = 0; i < NUMBER_OF_BUTTONS; ++i)
    {
        // a button bit is 0 while the button is pressed
        bool pressed = (portValue & (1 << (4 + i))) == 0;
        uint8_t column = BAR_COLUMN + i * BUTTON_SPACING;
        uint8_t attribute = pressed ? ATTR_YELLOW : ATTR_GRAY;
        putChar(BUTTONS_ROW, column, '(', attribute);
        putChar(BUTTONS_ROW, column + 1, pressed ? CH_PRESSED : ' ', attribute);
        putChar(BUTTONS_ROW, column + 2, ')', attribute);
    }
}

void drawPortValue(uint8_t portValue)
{
    for (uint8_t bit = 0; bit < 8; ++bit)
    {
        uint8_t column = BAR_COLUMN + (7 - bit) * 3 + 1;
        putChar(PORT_ROW + 1, column, (portValue & (1 << bit)) ? '1' : '0', ATTR_WHITE);
    }

    static const char hexDigits[] = "0123456789ABCDEF";
    uint8_t column = BAR_COLUMN + 8 * 3 + 2;
    putString(PORT_ROW + 1, column, "= ", ATTR_DARK_GRAY);
    putChar(PORT_ROW + 1, column + 2, hexDigits[portValue >> 4], ATTR_WHITE);
    putChar(PORT_ROW + 1, column + 3, hexDigits[portValue & 0xF], ATTR_WHITE);
    putChar(PORT_ROW + 1, column + 4, 'h', ATTR_WHITE);
}

uint8_t axisRow(uint8_t axis)
{
    return FIRST_AXIS_ROW + axis * AXIS_ROW_SPACING;
}

void drawStaticText()
{
    putString(TITLE_ROW, 3, "JSTest", ATTR_WHITE);
    putString(TITLE_ROW, 10, "- raw gameport values", ATTR_DARK_GRAY);

    static const char* const axisLabels[NUMBER_OF_AXES] =
    {
        "Axis 1  (A X)", "Axis 2  (A Y)", "Axis 3  (B X)", "Axis 4  (B Y)"
    };
    for (uint8_t i = 0; i < NUMBER_OF_AXES; ++i)
    {
        putString(axisRow(i), LABEL_COLUMN, axisLabels[i], ATTR_LIGHT_CYAN);
    }
    putString(BUTTONS_ROW, LABEL_COLUMN, "Buttons", ATTR_LIGHT_CYAN);
    putString(PORT_ROW + 1, LABEL_COLUMN, "Port 201h", ATTR_LIGHT_CYAN);

    for (uint8_t i = 0; i < NUMBER_OF_BUTTONS; ++i)
    {
        putChar(BUTTONS_ROW + 1, BAR_COLUMN + i * BUTTON_SPACING + 1, (char)('1' + i), ATTR_DARK_GRAY);
    }

    putString(PORT_ROW, BAR_COLUMN, "B4 B3 B2 B1 Y2 X2 Y1 X1", ATTR_DARK_GRAY);

    putString(HELP_ROW, 3, "ESC: quit    R: reset min/max    "
                           "The bars scale to the min/max seen so far.", ATTR_DARK_GRAY);
}

} // namespace

int main()
{
    setTextMode();
    disableCursor();
    drawStaticText();

    AxisRange ranges[NUMBER_OF_AXES];
    for (uint8_t i = 0; i < NUMBER_OF_AXES; ++i)
    {
        ranges[i].reset();
    }

    for (;;)
    {
        if (kbhit())
        {
            int ch = getch();
            if (ch == 0)
            {
                getch(); // discard the scan code of an extended key
            }
            else if (ch == 27 || ch == 'q' || ch == 'Q')
            {
                break;
            }
            else if (ch == 'r' || ch == 'R')
            {
                for (uint8_t i = 0; i < NUMBER_OF_AXES; ++i)
                {
                    ranges[i].reset();
                }
            }
        }

        // All axes have a similar range, so a reading that takes much longer
        // than the largest one seen so far comes from a missing axis (often
        // joystick B). Stop waiting for it early instead of polling with
        // interrupts disabled for the full timeout on every frame.
        uint16_t largestSeen = 0;
        for (uint8_t i = 0; i < NUMBER_OF_AXES; ++i)
        {
            if (ranges[i].valid && ranges[i].max > largestSeen) largestSeen = ranges[i].max;
        }
        uint16_t timeout = MAX_AXIS_TIMEOUT;
        if (largestSeen != 0)
        {
            uint32_t adaptive = (uint32_t)largestSeen * 4;
            if (adaptive < MIN_AXIS_TIMEOUT) adaptive = MIN_AXIS_TIMEOUT;
            if (adaptive < MAX_AXIS_TIMEOUT) timeout = (uint16_t)adaptive;
        }

        GameportState state = readGameport(timeout);
        for (uint8_t i = 0; i < NUMBER_OF_AXES; ++i)
        {
            ranges[i].update(state.axes[i]);
        }

        waitForVerticalRetrace();
        for (uint8_t i = 0; i < NUMBER_OF_AXES; ++i)
        {
            drawAxis(axisRow(i), state.axes[i], ranges[i]);
        }
        drawButtons(state.portValue);
        drawPortValue(state.portValue);
    }

    setTextMode(); // clears the screen and restores the cursor
    return 0;
}
