/* Procedural pixel art in the wallpaper palette: the spinning Earth, the lunar ground and the radio dish */
#ifndef ART_H
#define ART_H

#include "common.h"
#include "gui.h"

/* Sprite sizes, in art pixels (drawn at 2x) */
#define EARTH_D   28
#define DISH_W    24
#define DISH_H    20
#define GROUND_W  ((PANEL_W - 8) / 2)
#define GROUND_H  12

extern const uint32_t METAL[5];
/* The dish and the ground, drawn once by art_dish / art_ground; the dish's beacon */
extern uint32_t g_dish[(DISH_W + 2) * (DISH_H + 2)];
extern int g_dish_led_x, g_dish_led_y;
extern uint32_t g_ground[GROUND_W * GROUND_H];

/* The Earth turned to spin (radians), outlined, into out */
void art_earth(float spin, uint32_t out[(EARTH_D + 2) * (EARTH_D + 2)]);
void art_dish(void);
void art_ground(void);

#endif
