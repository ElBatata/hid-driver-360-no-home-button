// Teste da logica no PC: gcc -Wall -Wextra -fsanitize=address,undefined test.c logic.c -o test && ./test
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "logic.h"

static const uint8_t descriptor[] = {
	0x05, 0x01, 0x09, 0x05, 0xA1, 0x01, 0x85, 0x01,
	0x09, 0x30, 0x09, 0x31, 0x09, 0x32, 0x09, 0x35,          // X Y Z Rz
	0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x04, 0x81, 0x02,
	0x09, 0x39, 0x15, 0x00, 0x25, 0x07, 0x75, 0x04, 0x95, 0x01, 0x81, 0x42, // hat
	0x05, 0x09, 0x19, 0x01, 0x29, 0x0C, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x0C, 0x81, 0x02,
	0xC0,
};

int main(void)
{
	static HidInfo info;
	assert(hid_parse(descriptor, sizeof descriptor, &info));
	assert(info.uses_ids && hid_gamepad_report_id(&info) == 1);
	assert(hid_find_hat(&info, 1)->bit_offset == 32);
	assert(hid_find(&info, 9, 1, 1)->bit_offset == 36);

	Mapping m;
	memset(&m, 0, sizeof m);
	m.vid = 0x1234;
	m.pid = 0xABCD;
	m.invert = 1u << AXIS_Y;
	m.axis_count = 2;
	m.axes[0] = (AxisMap){ 0x30, AXIS_X };
	m.axes[1] = (AxisMap){ 0x31, AXIS_Y };
	m.button_count = 3;
	m.buttons[0] = (ButtonMap){ 8, 0, BTN_BACK };
	m.buttons[1] = (ButtonMap){ 9, 0, BTN_START };
	m.buttons[2] = (ButtonMap){ 8, 10, BTN_XBOX }; // botoes 8 + 9

	// hat neutro (8); botoes comecam no bit 36
	uint8_t p[6] = { 255, 0, 128, 128, 0x08, 0x00 };
	Report r;
#define RUN() (memset(&r, 0, sizeof r), hid_fill_report(p, sizeof p, &info, 1, &m, &r))
	RUN();
	assert(r.axis[AXIS_X] == 32767 && r.axis[AXIS_Y] == 32767); // Y invertido e limitado
	assert(r.has_hat && r.hat == HAT_NEUTRAL && !r.btn[BTN_XBOX]);
	p[5] = 0x10; // botao 8
	RUN();
	assert(r.btn[BTN_BACK] && !r.btn[BTN_XBOX]);
	assert(hid_pressed(p, sizeof p, &info, 1) == ((1u << 16) | (8 << 8)));
	p[5] = 0x30; // 8 e 9
	RUN();
	assert(r.btn[BTN_XBOX] && !r.btn[BTN_BACK] && !r.btn[BTN_START]);

	Capture c = { 0, 0 };
	assert(capture_step(&c, 0) == CAPTURE_WAIT);
	assert(capture_step(&c, (1u << 16) | (8 << 8)) == CAPTURE_WAIT);
	assert(capture_step(&c, (2u << 16) | (8 << 8) | 9) == CAPTURE_WAIT);
	assert(capture_step(&c, (1u << 16) | (9 << 8)) == CAPTURE_WAIT);
	assert(capture_step(&c, 0) == CAPTURE_DONE && c.best == ((2u << 16) | (8 << 8) | 9));
	c = (Capture){ 0, 0 };
	for (int i = 0; i < 59; i++)
		assert(capture_step(&c, 1u << 16) == CAPTURE_WAIT);
	assert(capture_step(&c, 1u << 16) == CAPTURE_SKIP);
	c = (Capture){ 0, 0 };
	capture_step(&c, 3u << 16);
	assert(capture_step(&c, 0) == CAPTURE_TOO_MANY);

	static char text[4096];
	static Mapping back[4];
	const int n = mapping_write_json(&m, 1, text, sizeof text - 1);
	assert(n > 0);
	text[n] = 0;
	assert(mapping_parse_json(text, back, 4) == 1);
	assert(!memcmp(&back[0], &m, sizeof m));
	// formato gravado pelo driver original (sem idx2)
	assert(mapping_parse_json("[{\"vid\":1,\"pid\":2,\"buttons\":[{\"idx\":3,\"field\":\"xbox\"}],"
		"\"invert\":{\"y\":true}}]", back, 4) == 1);
	assert(back[0].buttons[0].idx == 3 && !back[0].buttons[0].idx2 && back[0].invert == (1u << AXIS_Y));
	assert(mapping_parse_json("[{", back, 4) == -1);
	assert(mapping_parse_json("lixo", back, 4) == -1);
	assert(mapping_static(1356, 616)->button_count == 17);
	puts("OK");
	return 0;
}
