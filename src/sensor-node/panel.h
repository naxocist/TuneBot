// panel.h - the node's UI parts, motor driver and motor encoder.
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct
{
    bool button_pressed; // KY-004
    int32_t encoder_count; // N20 encoder edges on C1: + forward, - reverse
    bool encoder_c1, encoder_c2;
} panel_inputs_t;

typedef struct
{
    bool red, green, blue; // KY-016
    bool buzzer;           // KY-012
    int motor;             // -100..100 %
} panel_outputs_t;

void panel_init(void);
void panel_read_inputs(panel_inputs_t *in);
void panel_read_outputs(panel_outputs_t *out);
int32_t panel_encoder_count(void);

void panel_set_led(bool red, bool green, bool blue);
void panel_set_buzzer(bool on);
void panel_set_motor(int percent); // + forward, - reverse, 0 brake
