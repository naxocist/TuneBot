// panel.h - the node's button, RGB LED and buzzer.
#pragma once
#include <stdbool.h>

typedef struct
{
    bool button_pressed; // KY-004
} panel_inputs_t;

void panel_init(void);
void panel_read_inputs(panel_inputs_t *in);

void panel_set_led(bool red, bool green, bool blue);
void panel_set_buzzer(bool on);
