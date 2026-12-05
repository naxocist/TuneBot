// panel.h - the node's UI parts, motor driver and motor encoder (TuneBot Wiring, "Guitar node" tabs).
// Nothing drives the outputs yet: panel_init() holds them all off so the motor stays still at boot.
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct
{
    int32_t knob_steps; // KY-040: + clockwise, - counter-clockwise
    bool knob_pressed;
    bool button_pressed; // KY-004
    int32_t encoder_count; // N20 encoder edges on C1: + forward, - reverse
    bool encoder_c1, encoder_c2;
} panel_inputs_t;

typedef struct
{
    bool red, green, blue; // KY-016
    bool buzzer;           // KY-012
    bool pwma, ain1, ain2; // TB6612FNG channel A
} panel_outputs_t;

void panel_init(void);
void panel_read_inputs(panel_inputs_t *in);
void panel_read_outputs(panel_outputs_t *out); // the level each pin is actually driving
