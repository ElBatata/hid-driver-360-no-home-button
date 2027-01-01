// Parser de descritor HID reduzido (mesmo comportamento do derivado da LUFA no original),
// mapeamentos e JSON. Sem malloc, sem ponto flutuante, sem divisao de 64 bits.
#include "logic.h"

#include <stddef.h>
#include <string.h>

typedef struct {
	uint16_t page;
	uint8_t size, count, id;
	int32_t lmin, lmax;
} Global;

static int32_t signed_item(uint32_t value, uint32_t size)
{
	if (size && size < 4 && (value & (1u << (size * 8 - 1))))
		value |= UINT32_MAX << (size * 8);
	return (int32_t)value;
}

bool hid_parse(const uint8_t *desc, uint32_t len, HidInfo *info)
{
	Global g[2];
	int depth = 0;
	uint16_t usages[8];
	int nusages = 0;
	uint32_t umin = 0, umax = 0;
	uint16_t offsets[256]; // bits de entrada ja usados em cada report ID
	uint32_t i = 0;

	memset(g, 0, sizeof g);
	memset(offsets, 0, sizeof offsets);
	memset(info, 0, sizeof *info);

	while (i < len) {
		const uint8_t item = desc[i++];
		const uint32_t n = (item & 3) == 3 ? 4 : (item & 3);
		uint32_t data = 0;
		if (i + n > len)
			return false;
		for (uint32_t k = 0; k < n; k++)
			data |= (uint32_t)desc[i + k] << (8 * k);
		i += n;

		Global *s = &g[depth];
		switch (item & 0xFC) {
		case 0x04: s->page = (uint16_t)data; break;
		case 0x14: s->lmin = signed_item(data, n); break;
		case 0x24: s->lmax = s->lmin < 0 ? signed_item(data, n) : (int32_t)data; break;
		case 0x74: s->size = (uint8_t)data; break;
		case 0x94: s->count = (uint8_t)data; break;
		case 0x84: s->id = (uint8_t)data; info->uses_ids = true; break;
		case 0xA4:
			if (depth == 1)
				return false;
			g[1] = g[0];
			depth = 1;
			break;
		case 0xB4:
			if (depth == 0)
				return false;
			depth = 0;
			break;
		case 0x08:
			if (nusages == 8)
				return false;
			if (n == 4)
				s->page = (uint16_t)(data >> 16);
			usages[nusages++] = (uint16_t)data;
			break;
		case 0x18: umin = data; break;
		case 0x28: umax = data; break;
		case 0x80:   // Input
		case 0x90:   // Output
		case 0xB0: { // Feature
			for (int r = 0; r < s->count; r++) {
				uint16_t usage = 0;
				if (nusages) {
					usage = usages[0];
					for (int k = 1; k < nusages; k++)
						usages[k - 1] = usages[k];
					nusages--;
				} else if (umin <= umax) {
					usage = (uint16_t)umin++;
				}
				if ((item & 0xFC) != 0x80)
					continue;
				const uint16_t offset = offsets[s->id];
				offsets[s->id] = (uint16_t)(offset + s->size);
				if (!(data & 1) && info->count < HID_MAX_FIELDS) {
					HidField *f = &info->fields[info->count++];
					f->page = s->page;
					f->usage = usage;
					f->bit_offset = offset;
					f->bit_size = s->size;
					f->report_id = s->id;
					f->lmin = s->lmin;
					f->lmax = s->lmax;
				}
			}
			umin = umax = 0;
			nusages = 0;
			break;
		}
		case 0xA0: // Collection consome um usage
			if (nusages) {
				for (int k = 1; k < nusages; k++)
					usages[k - 1] = usages[k];
			}
			umin = umax = 0;
			nusages = 0;
			break;
		case 0xC0: umin = umax = 0; nusages = 0; break;
		default: break;
		}
	}
	return info->count > 0;
}

const HidField *hid_find(const HidInfo *info, uint16_t page, uint16_t usage, uint8_t report_id)
{
	for (int i = 0; i < info->count; i++) {
		const HidField *f = &info->fields[i];
		if (f->page == page && f->usage == usage && (!info->uses_ids || f->report_id == report_id))
			return f;
	}
	return NULL;
}

const HidField *hid_find_hat(const HidInfo *info, uint8_t report_id)
{
	for (int i = 0; i < info->count; i++) {
		const HidField *f = &info->fields[i];
		if (f->page == 1 && f->usage == 0x39 && (!info->uses_ids || f->report_id == report_id) &&
			(int32_t)((uint32_t)f->lmax - (uint32_t)f->lmin) <= 16)
			return f;
	}
	return NULL;
}

uint8_t hid_gamepad_report_id(const HidInfo *info)
{
	if (!info->uses_ids)
		return 0;
	for (int i = 0; i < info->count; i++) {
		const HidField *f = &info->fields[i];
		if (f->page == 1 && f->usage >= 0x30 && f->usage <= 0x35)
			return f->report_id;
	}
	return 0;
}

bool hid_value(const uint8_t *payload, uint32_t len, const HidField *f, uint32_t *value)
{
	if ((uint32_t)f->bit_offset + f->bit_size > len * 8)
		return false;
	uint32_t v = 0;
	for (uint32_t i = 0; i < f->bit_size && i < 32; i++) {
		const uint32_t bit = f->bit_offset + i;
		if (payload[bit / 8] & (1u << (bit % 8)))
			v |= 1u << i;
	}
	*value = v;
	return true;
}

bool hid_button_down(const uint8_t *payload, uint32_t len, const HidInfo *info, uint8_t idx, uint8_t report_id)
{
	uint32_t v = 0;
	const HidField *f = hid_find(info, 9, (uint16_t)(idx + 1), report_id);
	return f && f->report_id == report_id && hid_value(payload, len, f, &v) && v;
}

int16_t hid_scale(uint32_t value, const HidField *f)
{
	int32_t raw = (int32_t)value;
	if (f->lmin < 0 && f->bit_size && f->bit_size < 32 && (value & (1u << (f->bit_size - 1))))
		raw = (int32_t)(value | (UINT32_MAX << f->bit_size));
	if (f->lmax <= f->lmin)
		return (int16_t)raw;
	if (raw < f->lmin)
		raw = f->lmin;
	if (raw > f->lmax)
		raw = f->lmax;
	uint32_t r = (uint32_t)raw - (uint32_t)f->lmin;
	uint32_t d = (uint32_t)f->lmax - (uint32_t)f->lmin;
	while (d > 65535) {
		d >>= 1;
		r >>= 1;
	}
	return (int16_t)((int32_t)((r * 65535u + d / 2) / d) - 32768);
}

void hid_fill_report(const uint8_t *payload, uint32_t len, const HidInfo *info, uint8_t report_id,
	const Mapping *map, Report *out)
{
	for (int i = 0; i < map->axis_count; i++) {
		const AxisMap *a = &map->axes[i];
		const HidField *f = hid_find(info, 1, a->usage, report_id);
		uint32_t v;
		if (!f || f->report_id != report_id || !hid_value(payload, len, f, &v))
			continue;
		int32_t result = hid_scale(v, f);
		if (map->invert & (1u << (a->usage - 0x30)))
			result = -result;
		if (result > 32767)
			result = 32767;
		// Gatilho num eixo com sinal: repouso no centro nao pode virar gatilho meio apertado.
		if (a->field == AXIS_RX || a->field == AXIS_RY) { // gatilhos saem de 0 a 255
			if (f->lmin < 0)
				result = result > 0 ? result * 255 / 32767 : 0;
			else
				result = ((result + 32768) * 255 + 32767) / 65535;
		} else {
			result = axis_calibrate((int16_t)result, map->center[a->field], map->deadzone[a->field]);
		}
		out->axis[a->field] = (int16_t)result;
	}

	const HidField *hat = hid_find_hat(info, report_id);
	uint32_t h;
	if (hat && hat->report_id == report_id && hid_value(payload, len, hat, &h)) {
		out->has_hat = true;
		const int32_t direction = (int32_t)h - hat->lmin; // alguns controles contam de 1 a 8
		out->hat = direction >= 0 && direction <= 7 ? (uint8_t)direction : HAT_NEUTRAL;
	}

	bool used[256];
	memset(used, 0, sizeof used);
	// Combos primeiro: os dois botoes deixam de acionar as funcoes individuais.
	for (int i = 0; i < map->button_count; i++) {
		const ButtonMap *b = &map->buttons[i];
		if (!b->idx2)
			continue;
		const uint8_t second = (uint8_t)(b->idx2 - 1);
		if (hid_button_down(payload, len, info, b->idx, report_id) &&
			hid_button_down(payload, len, info, second, report_id)) {
			out->btn[b->field] = 1;
			used[b->idx] = used[second] = true;
		}
	}
	for (int i = 0; i < map->button_count; i++) {
		const ButtonMap *b = &map->buttons[i];
		if (!b->idx2 && !used[b->idx] && hid_button_down(payload, len, info, b->idx, report_id))
			out->btn[b->field] = 1;
	}
}

uint32_t hid_pressed(const uint8_t *payload, uint32_t len, const HidInfo *info, uint8_t report_id)
{
	uint32_t count = 0, first = 0, second = 0;
	for (int i = 0; i < info->count; i++) {
		const HidField *f = &info->fields[i];
		uint32_t v;
		if (f->page != 9 || f->usage < 1 || f->usage > 255 || f->report_id != report_id)
			continue;
		if (!hid_value(payload, len, f, &v) || !v)
			continue;
		if (count == 0)
			first = f->usage - 1u;
		else if (count == 1)
			second = f->usage - 1u;
		count++;
	}
	return (count << 16) | (first << 8) | second;
}

int capture_step(Capture *c, uint32_t pressed)
{
	if ((pressed >> 16) == 0) {
		if (!c->best)
			return CAPTURE_WAIT;
		return (c->best >> 16) > 2 ? CAPTURE_TOO_MANY : CAPTURE_DONE;
	}
	if ((pressed >> 16) > (c->best >> 16))
		c->best = pressed;
	return ++c->held >= 60 ? CAPTURE_SKIP : CAPTURE_WAIT; // 60 x 50 ms = 3 s
}

bool hold_step(Hold *h, bool down)
{
	if (h->done)
		return false;
	if (h->age < UINT16_MAX)
		h->age++;
	if (!down) {
		h->held = 0;
		h->done = h->age >= 50;
		return false;
	}
	if (++h->held < 60)
		return false;
	h->done = true;
	return true;
}

void map_button_bits(const Mapping *map, uint32_t bits, Report *out)
{
	bool used[32] = { false };
	memset(out->btn, 0, sizeof out->btn);
	for (int i = 0; i < map->button_count; i++) {
		const ButtonMap *b = &map->buttons[i];
		if (!b->idx2 || b->idx >= 32 || b->idx2 > 32)
			continue;
		const unsigned second = b->idx2 - 1u;
		if ((bits >> b->idx & 1) && (bits >> second & 1)) {
			out->btn[b->field] = 1;
			used[b->idx] = used[second] = true;
		}
	}
	for (int i = 0; i < map->button_count; i++) {
		const ButtonMap *b = &map->buttons[i];
		if (!b->idx2 && b->idx < 32 && !used[b->idx] && (bits >> b->idx & 1))
			out->btn[b->field] = 1;
	}
}

bool mapping_uses(const Mapping *map, uint32_t pressed)
{
	const uint32_t count = pressed >> 16, first = (pressed >> 8) & 0xFF, second = pressed & 0xFF;
	for (int i = 0; i < map->button_count; i++) {
		const ButtonMap *b = &map->buttons[i];
		if (count == 1 && !b->idx2 && b->idx == first)
			return true;
		if (count == 2 && b->idx2 && ((b->idx == first && b->idx2 - 1u == second) ||
				(b->idx == second && b->idx2 - 1u == first)))
			return true;
	}
	return false;
}

int16_t axis_calibrate(int16_t value, int16_t center, uint16_t deadzone)
{
	if (!center && !deadzone)
		return value;
	if (center <= -32768)
		center = -32767;
	if (center >= 32767)
		center = 32766;
	if (deadzone > 32766)
		deadzone = 32766;
	int32_t v = value;
	if (v >= center)
		v = (v - center) * 32767 / (32767 - center);
	else
		v = -((center - v) * 32768 / (center + 32768));
	if (v > 0)
		v = v <= deadzone ? 0 : (v - deadzone) * 32767 / (32767 - deadzone);
	else if (v < 0)
		v = -v <= deadzone ? 0 : -((-v - deadzone) * 32768 / (32768 - deadzone));
	return (int16_t)v;
}

int axis_capture_detect(const int16_t baseline[AXIS_COUNT], const int16_t current[AXIS_COUNT],
	uint8_t available, uint8_t used, bool *invert)
{
	int best = -1;
	int32_t largest = 0, second = 0, selected_delta = 0;
	for (int i = 0; i < AXIS_COUNT; i++) {
		if (!(available & (1u << i)) || (used & (1u << i)))
			continue;
		const int32_t delta = (int32_t)current[i] - baseline[i];
		const int32_t magnitude = delta < 0 ? -delta : delta;
		if (magnitude > largest) {
			second = largest;
			largest = magnitude;
			selected_delta = delta;
			best = i;
		} else if (magnitude > second) {
			second = magnitude;
		}
	}
	if (largest < 16000 || second >= largest * 3 / 4)
		return -1;
	*invert = selected_delta < 0;
	return best;
}

void mapping_set_axis(Mapping *map, int source, uint8_t target, bool invert, int16_t rest)
{
	int count = 0;
	for (int i = 0; i < map->axis_count; i++) {
		const AxisMap a = map->axes[i];
		if (a.field != target && a.usage != 0x30 + source)
			map->axes[count++] = a;
	}
	map->axes[count++] = (AxisMap){ (uint16_t)(0x30 + source), target };
	map->axis_count = (uint8_t)count;
	map->invert = (uint8_t)(invert ? map->invert | (1u << source) : map->invert & ~(1u << source));
	map->center[target] = 0;
	map->deadzone[target] = 0;
	if (target == AXIS_RX || target == AXIS_RY)
		return;
	int32_t center = invert ? -(int32_t)rest : rest;
	// Repouso muito fora do meio indica analogico segurado: nao calibra o centro.
	if (center > -8000 && center < 8000)
		map->center[target] = (int16_t)center;
	map->deadzone[target] = 1600;
}

// ---------------------------------------------------------------- mapeamentos prontos

#define AXES { { 0x30, AXIS_X }, { 0x31, AXIS_Y }, { 0x32, AXIS_Z }, { 0x33, AXIS_RX }, { 0x34, AXIS_RY }, \
	{ 0x35, AXIS_RZ } }
#define INVERT_STICKS ((1u << AXIS_Y) | (1u << AXIS_RZ))
#define PS_BUTTONS { { 1, 0, BTN_A }, { 2, 0, BTN_B }, { 0, 0, BTN_X }, { 3, 0, BTN_Y }, { 4, 0, BTN_LB }, \
	{ 5, 0, BTN_RB }, { 8, 0, BTN_BACK }, { 9, 0, BTN_START }, { 10, 0, BTN_L3 }, { 11, 0, BTN_R3 }, \
	{ 12, 0, BTN_XBOX } }
#define PS(v, p) { v, p, 6, 11, INVERT_STICKS, AXES, PS_BUTTONS, { 0 }, { 0 } }

static const Mapping static_maps[] = {
	{ 1356, 616, 6, 17, INVERT_STICKS, AXES, { // DualShock 3
		{ 14, 0, BTN_A }, { 13, 0, BTN_B }, { 15, 0, BTN_X }, { 12, 0, BTN_Y }, { 10, 0, BTN_LB },
		{ 11, 0, BTN_RB }, { 8, 0, BTN_LT }, { 9, 0, BTN_RT }, { 0, 0, BTN_BACK }, { 3, 0, BTN_START },
		{ 1, 0, BTN_L3 }, { 2, 0, BTN_R3 }, { 16, 0, BTN_XBOX }, { 7, 0, BTN_LEFT }, { 5, 0, BTN_RIGHT },
		{ 4, 0, BTN_UP }, { 6, 0, BTN_DOWN } }, { 0 }, { 0 } },
	PS(1356, 2508), PS(1356, 1476), PS(1356, 0x0BA0), PS(1356, 3302), PS(1356, 0x0DF2),
	PS(0x057E, 0x2009), // Switch Pro: relatorio decodificado a parte
};

const Mapping *mapping_static(uint16_t vid, uint16_t pid)
{
	for (size_t i = 0; i < sizeof static_maps / sizeof static_maps[0]; i++)
		if (static_maps[i].vid == vid && static_maps[i].pid == pid)
			return &static_maps[i];
	return NULL;
}

// ---------------------------------------------------------------- JSON

static const char *const axis_names[AXIS_COUNT] = { "x", "y", "z", "rx", "ry", "rz" };
static const char *const button_names[BTN_COUNT] = {
	"a_button", "b_button", "x_button", "y_button", "l1", "r1", "l2", "r2",
	"back", "start", "l3", "r3", "xbox", "dpad_left", "dpad_right", "dpad_up", "dpad_down"
};

typedef struct { const char *p; bool bad; } Json;

static void ws(Json *j)
{
	while (*j->p == ' ' || *j->p == '\t' || *j->p == '\r' || *j->p == '\n')
		j->p++;
}

static bool eat(Json *j, char c)
{
	ws(j);
	if (*j->p != c)
		return false;
	j->p++;
	return true;
}

static void need(Json *j, char c)
{
	if (!eat(j, c))
		j->bad = true;
}

static void string(Json *j, char *out, int size)
{
	int n = 0;
	need(j, '"');
	while (!j->bad && *j->p != '"') {
		if (!*j->p || *j->p == '\\') { // nenhum nome usado aqui tem escape
			j->bad = true;
			return;
		}
		if (n < size - 1)
			out[n++] = *j->p;
		j->p++;
	}
	out[n] = 0;
	need(j, '"');
}

static uint32_t number(Json *j)
{
	uint32_t v = 0;
	ws(j);
	if (*j->p < '0' || *j->p > '9')
		j->bad = true;
	while (*j->p >= '0' && *j->p <= '9')
		v = v * 10 + (uint32_t)(*j->p++ - '0');
	return v;
}

static bool boolean(Json *j)
{
	ws(j);
	const char *word = *j->p == 't' ? "true" : "false";
	const bool value = *j->p == 't';
	for (; *word; word++)
		if (*j->p++ != *word) {
			j->bad = true;
			j->p--;
			break;
		}
	return value;
}

// Proxima chave de um objeto; first controla a virgula.
static bool next_key(Json *j, bool *first, char *key, int size)
{
	if (j->bad || eat(j, '}'))
		return false;
	if (!*first)
		need(j, ',');
	*first = false;
	string(j, key, size);
	need(j, ':');
	return !j->bad;
}

static bool next_element(Json *j, bool *first)
{
	if (j->bad || eat(j, ']'))
		return false;
	if (!*first)
		need(j, ',');
	*first = false;
	return !j->bad;
}

static int find_name(const char *const *names, int count, const char *name)
{
	for (int i = 0; i < count; i++)
		if (!strcmp(names[i], name))
			return i;
	return -1;
}

static void calibration_values(Json *j, Mapping *m, bool centers)
{
	bool first = true;
	char axis[4];
	need(j, '{');
	while (next_key(j, &first, axis, sizeof axis)) {
		ws(j);
		const bool negative = centers && eat(j, '-');
		const uint32_t value = number(j);
		const int a = find_name(axis_names, AXIS_COUNT, axis);
		if (a < 0 || value > 32766u + (uint32_t)(centers && negative)) {
			j->bad = true;
			continue;
		}
		if (centers)
			m->center[a] = negative ? -(int16_t)value : (int16_t)value;
		else
			m->deadzone[a] = (uint16_t)value;
	}
}

// axes: {"usage":n,"field":s}; buttons: {"idx":n,"idx2":n,"field":s}
static void entries(Json *j, Mapping *m, bool axes)
{
	bool first = true;
	need(j, '[');
	while (next_element(j, &first)) {
		bool first_key = true;
		char key[12], name[16] = "";
		uint32_t number_value = 0, idx2 = 0;
		bool has_idx2 = false;
		need(j, '{');
		while (next_key(j, &first_key, key, sizeof key)) {
			if (!strcmp(key, "field"))
				string(j, name, sizeof name);
			else if (!strcmp(key, "idx2")) {
				idx2 = number(j);
				has_idx2 = true;
			} else
				number_value = number(j);
		}
		const int field = axes ? find_name(axis_names, AXIS_COUNT, name) : find_name(button_names, BTN_COUNT, name);
		if (field < 0)
			continue;
		if (axes && m->axis_count < AXIS_COUNT && number_value >= 0x30 && number_value <= 0x35) {
			m->axes[m->axis_count].usage = (uint16_t)number_value;
			m->axes[m->axis_count++].field = (uint8_t)field;
		} else if (!axes && m->button_count < MAP_MAX_BUTTONS && number_value < 255 && idx2 < 255) {
			ButtonMap *b = &m->buttons[m->button_count++];
			b->idx = (uint8_t)number_value;
			b->idx2 = has_idx2 ? (uint8_t)(idx2 + 1) : 0;
			b->field = (uint8_t)field;
		}
	}
}

int mapping_parse_json(const char *text, Mapping *maps, int max)
{
	Json j = { text, false };
	int count = 0;
	bool first = true;
	need(&j, '[');
	while (next_element(&j, &first)) {
		Mapping m;
		bool first_key = true;
		char key[12];
		memset(&m, 0, sizeof m);
		need(&j, '{');
		while (next_key(&j, &first_key, key, sizeof key)) {
			if (!strcmp(key, "vid"))
				m.vid = (uint16_t)number(&j);
			else if (!strcmp(key, "pid"))
				m.pid = (uint16_t)number(&j);
			else if (!strcmp(key, "axes"))
				entries(&j, &m, true);
			else if (!strcmp(key, "center"))
				calibration_values(&j, &m, true);
			else if (!strcmp(key, "deadzone"))
				calibration_values(&j, &m, false);
			else if (!strcmp(key, "buttons"))
				entries(&j, &m, false);
			else if (!strcmp(key, "invert")) {
				bool first_axis = true;
				char axis[4];
				need(&j, '{');
				while (next_key(&j, &first_axis, axis, sizeof axis)) {
					const bool on = boolean(&j);
					const int a = find_name(axis_names, AXIS_COUNT, axis);
					if (on && a >= 0)
						m.invert |= (uint8_t)(1u << a);
				}
			} else
				j.bad = true;
		}
		if (!j.bad && count < max)
			maps[count++] = m;
	}
	return j.bad ? -1 : count;
}

typedef struct { char *out; int size, n; } Text;

static void put(Text *t, const char *s)
{
	for (; *s; s++, t->n++)
		if (t->n < t->size)
			t->out[t->n] = *s;
}

static void put_number(Text *t, uint32_t v)
{
	char digits[11];
	int i = 10;
	digits[10] = 0;
	do {
		digits[--i] = (char)('0' + v % 10);
		v /= 10;
	} while (v);
	put(t, digits + i);
}

int mapping_write_json(const Mapping *maps, int count, char *out, int size)
{
	Text t = { out, size, 0 };
	put(&t, "[\n");
	for (int i = 0; i < count; i++) {
		const Mapping *m = &maps[i];
		put(&t, i ? ",\n  {\"vid\": " : "  {\"vid\": ");
		put_number(&t, m->vid);
		put(&t, ", \"pid\": ");
		put_number(&t, m->pid);
		put(&t, ",\n   \"axes\": [");
		for (int a = 0; a < m->axis_count; a++) {
			put(&t, a ? ", {\"usage\": " : "{\"usage\": ");
			put_number(&t, m->axes[a].usage);
			put(&t, ", \"field\": \"");
			put(&t, axis_names[m->axes[a].field]);
			put(&t, "\"}");
		}
		put(&t, "],\n   \"buttons\": [");
		for (int b = 0; b < m->button_count; b++) {
			put(&t, b ? ", {\"idx\": " : "{\"idx\": ");
			put_number(&t, m->buttons[b].idx);
			if (m->buttons[b].idx2) {
				put(&t, ", \"idx2\": ");
				put_number(&t, m->buttons[b].idx2 - 1u);
			}
			put(&t, ", \"field\": \"");
			put(&t, button_names[m->buttons[b].field]);
			put(&t, "\"}");
		}
		put(&t, "],\n   \"invert\": {");
		for (int a = 0; a < AXIS_COUNT; a++) {
			put(&t, a ? ", \"" : "\"");
			put(&t, axis_names[a]);
			put(&t, m->invert & (1u << a) ? "\": true" : "\": false");
		}
		put(&t, "}");
		bool calibrated = false;
		for (int a = 0; a < AXIS_COUNT; a++)
			calibrated = calibrated || m->center[a] || m->deadzone[a];
		if (calibrated) {
			put(&t, ",\n   \"center\": {");
			for (int a = 0; a < AXIS_COUNT; a++) {
				put(&t, a ? ", \"" : "\"");
				put(&t, axis_names[a]);
				put(&t, "\": ");
				if (m->center[a] < 0)
					put(&t, "-");
				put_number(&t, m->center[a] < 0 ? (uint32_t)-(int32_t)m->center[a] : (uint32_t)m->center[a]);
			}
			put(&t, "},\n   \"deadzone\": {");
			for (int a = 0; a < AXIS_COUNT; a++) {
				put(&t, a ? ", \"" : "\"");
				put(&t, axis_names[a]);
				put(&t, "\": ");
				put_number(&t, m->deadzone[a]);
			}
			put(&t, "}");
		}
		put(&t, "}");
	}
	put(&t, "\n]\n");
	return t.n <= size ? t.n : -1;
}
