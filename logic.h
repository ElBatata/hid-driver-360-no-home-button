// Logica sem dependencia do console: parser HID, mapeamentos, JSON e combo. Testada no PC.
#ifndef HID_LOGIC_H
#define HID_LOGIC_H

#include <stdbool.h>
#include <stdint.h>

enum { // saidas; a ordem segue os nomes do hiddriver.json
	BTN_A, BTN_B, BTN_X, BTN_Y, BTN_LB, BTN_RB, BTN_LT, BTN_RT, BTN_BACK, BTN_START, BTN_L3, BTN_R3,
	BTN_XBOX, BTN_LEFT, BTN_RIGHT, BTN_UP, BTN_DOWN, BTN_COUNT
};
enum { AXIS_X, AXIS_Y, AXIS_Z, AXIS_RX, AXIS_RY, AXIS_RZ, AXIS_COUNT };
enum { HID_MAX_FIELDS = 160, MAP_MAX_BUTTONS = 32, MAP_MAX = 16, HAT_NEUTRAL = 8 };

typedef struct {
	uint16_t page, usage, bit_offset;
	uint8_t bit_size, report_id;
	int32_t lmin, lmax;
} HidField;

typedef struct {
	HidField fields[HID_MAX_FIELDS]; // so campos de entrada (IN)
	int count;
	bool uses_ids;
} HidInfo;

typedef struct { uint8_t idx, idx2; /* botao do combo + 1; 0 = sem combo */ uint8_t field; } ButtonMap;
typedef struct { uint16_t usage; uint8_t field; } AxisMap;

typedef struct {
	uint16_t vid, pid;
	uint8_t axis_count, button_count, invert; // invert: bit n = eixo n
	AxisMap axes[AXIS_COUNT];
	ButtonMap buttons[MAP_MAX_BUTTONS];
} Mapping;

typedef struct {
	bool has_hat;
	uint8_t hat;
	int16_t axis[AXIS_COUNT];
	uint8_t btn[BTN_COUNT];
} Report;

bool hid_parse(const uint8_t *desc, uint32_t len, HidInfo *info);
uint8_t hid_gamepad_report_id(const HidInfo *info);
const HidField *hid_find(const HidInfo *info, uint16_t page, uint16_t usage, uint8_t report_id);
const HidField *hid_find_hat(const HidInfo *info, uint8_t report_id);
bool hid_value(const uint8_t *payload, uint32_t len, const HidField *field, uint32_t *value);
bool hid_button_down(const uint8_t *payload, uint32_t len, const HidInfo *info, uint8_t idx, uint8_t report_id);
int16_t hid_scale(uint32_t value, const HidField *field);
void hid_fill_report(const uint8_t *payload, uint32_t len, const HidInfo *info, uint8_t report_id,
	const Mapping *map, Report *out);
// (quantidade << 16) | (botaoA << 8) | botaoB
uint32_t hid_pressed(const uint8_t *payload, uint32_t len, const HidInfo *info, uint8_t report_id);

typedef struct { uint32_t best, held; } Capture;
enum { CAPTURE_WAIT, CAPTURE_DONE, CAPTURE_SKIP, CAPTURE_TOO_MANY };
// Chamar a cada 50 ms com o estado atual.
int capture_step(Capture *capture, uint32_t pressed);

const Mapping *mapping_static(uint16_t vid, uint16_t pid);
int mapping_parse_json(const char *text, Mapping *maps, int max); // -1 = erro
int mapping_write_json(const Mapping *maps, int count, char *out, int size); // bytes, -1 = nao coube

#endif
