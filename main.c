// hiddriver360 como plugin do xsdk. Porte de main.cpp/Detours.h (EinTim23; Detours de iMoD1998).
// Os enderecos fixos sao os do original: dashboards 17559 (retail) e 17489 (devkit).
// Nao testado em console.
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "logic.h"
#include "xsdk/kernel.h"
#include "xsdk/plugin.h"

#define LOG_PATH "\\Device\\Harddisk0\\Partition1\\hiddriver.log"
#define MAP_PATH "\\Device\\Harddisk0\\Partition1\\hiddriver.json"
#define CONTEXT_BASE 0x10000005u
#define ADDR(f) ((uint32_t)(uintptr_t)(f))

enum {
	SLOTS = 4,
	DESC_MAX = 4096,
	REPORT_MAX = 2048,
	PAGE_RWX = 0x40,
	STATUS_OK = 0,
	ERR_SUCCESS = 0,
	ERR_INVALID_PARAMETER = 87,
	ERR_NOT_CONNECTED = 1167,
};

// ---------------------------------------------------------------- estruturas do driver USB

typedef struct {
	uint32_t endpoint, callback, saved_endpoint;
	uint8_t padding[4];
	uint8_t flags, controller_index, pad2, endpoint_index;
	void *buffer;
	uint32_t length;
} UsbTrb;

typedef struct {
	uint8_t request_type, request;
	uint16_t value, index, length;
} UsbPacket;

typedef struct {
	UsbTrb trb;
	uint8_t pad[4];
	UsbPacket packet;
} UsbControlTrb;

typedef struct Extension Extension;
typedef struct { Extension *driver; } DeviceHandle;

struct Extension {
	DeviceHandle *device;
	UsbTrb interrupt_trb;
	uint8_t interface_number, gap20[3];
	UsbControlTrb control_trb;
	uint8_t gap4C[4];
	uint32_t cleanup_handler;
	uint8_t gap54[24];
	uint32_t queue;
	uint8_t always_one, always_one_two, unknown_flag, always_zero;
	uint8_t cleanup_done, init_pending, always_zero_two, device_type, always_zero_three, always_zero_four;
};

_Static_assert(offsetof(Extension, interrupt_trb) == 4, "o callback subtrai 4");
_Static_assert(offsetof(Extension, control_trb) == 36, "o callback subtrai 36");

// Memoria que o USB acessa: uma area fisica contigua por controle.
typedef struct {
	Extension ext;
	uint8_t descriptor[DESC_MAX];
	uint8_t report[REPORT_MAX];
	UsbTrb out_trb; // handshake do Switch Pro
	uint8_t ds3_start[4], nintendo_hello[2], nintendo_hid_only[2];
} Dma;

enum { NIN_INITIAL, NIN_HANDSHAKE, NIN_DONE };

typedef struct {
	volatile bool used, ready;
	DeviceHandle *device;
	Dma *dma;
	uint16_t vid, pid, descriptor_length, packet_size;
	uint8_t user_index, report_id, nintendo, getting_descriptor;
	uint32_t context, packet_number, generation;
	const Mapping *map;
	Report state;
	HidInfo info;
	volatile bool input_held;   // algum comando acionado agora
	volatile uint32_t raw_pressed; // botoes fisicos, no formato de hid_pressed
	Hold hold;
	bool guide_down;
	volatile int16_t raw_axis[AXIS_COUNT]; // eixos fisicos, para o assistente
	volatile uint8_t raw_axis_mask;
	bool removing;             // desconectado, esperando o USB devolver as transferencias
	uint8_t pending_transfers; // transferencias na fila do USB
	uint8_t usb_errors;        // falhas seguidas de leitura
} Slot;

static Slot slots[SLOTS];

static Mapping dynamic_maps[MAP_MAX];
static int dynamic_count;

static volatile int mapping_slot = -1;
static volatile uint32_t mapping_pressed;
static volatile uint32_t mapping_tapped; // maior aperto desde a ultima leitura do assistente

// ---------------------------------------------------------------- funcoes achadas em tempo de execucao

static uint8_t *(*UsbdGetDeviceDescriptor)(DeviceHandle *);
static uint8_t *(*UsbdGetInterfaceDescriptor)(DeviceHandle *);
static uint8_t *(*UsbdGetEndpointDescriptor)(DeviceHandle *, int, int, int);
static int (*UsbdAddDeviceComplete)(DeviceHandle *, int);
static NTSTATUS (*UsbdOpenDefaultEndpoint)(DeviceHandle *, uint32_t *);
static NTSTATUS (*UsbdOpenEndpoint)(DeviceHandle *, int, int, int, int, uint32_t *);
static int (*UsbdGetDeviceSpeed)(DeviceHandle *);
static int (*UsbdQueueAsyncTransfer)(DeviceHandle *, void *);
static int (*XamUserBindDeviceCallback)(uint32_t, uint32_t, uint8_t, int, uint8_t *);
static int (*UsbdPowerDownNotification)(void);
static int (*UsbdDriverEntry)(void);
static void (*XNotifyQueueUI)(uint32_t, uint32_t, uint64_t, const uint16_t *, void *);
static void (*XamInputSendXenonButtonPress)(uint32_t);
static void (*HalSendSMCMessage)(void *, void *);
static void *xam_get_capabilities, *xam_set_state, *xinputd_read_state;

// ---------------------------------------------------------------- hooks

static void flush_code(void *address, uint32_t bytes)
{
	for (uintptr_t p = (uintptr_t)address & ~3u; p < (uintptr_t)address + bytes; p += 4)
		__asm__ volatile("dcbst 0,%0\n\tsync\n\ticbi 0,%0\n\tsync\n\tisync" : : "r"(p) : "memory");
}

static void patch32(uint32_t address, uint32_t value)
{
	*(volatile uint32_t *)(uintptr_t)address = value;
	flush_code((void *)(uintptr_t)address, 4);
}

// Trampolins precisam ficar em pagina de codigo; a protecao e liberada antes de escrever.
__asm__(".section .text.tramp,\"ax\"\n"
	".balign 4096\n"
	".globl tramp_area\n"
	"tramp_area: .space 4096\n"
	".previous\n");
extern uint32_t tramp_area[1024];
static uint32_t tramp_used;

#define LIS(r, v) (0x3C000000u | ((uint32_t)(r) << 21) | ((v) & 0xFFFF))
#define ORI(r, v) (0x60000000u | ((uint32_t)(r) << 21) | ((uint32_t)(r) << 16) | ((v) & 0xFFFF))
#define MTCTR_R0 0x7C0903A6u
#define BCCTR(bo, bi, lk) (0x4C000420u | ((uint32_t)(bo) << 21) | ((uint32_t)(bi) << 16) | (lk))
#define STD_R0 0xF801FFD0u // std r0,-0x30(r1)
#define LD_R0 0xE801FFD0u  // ld r0,-0x30(r1)

static int far_branch(uint32_t *out, uint32_t target, int linked, bool preserve, uint32_t bo, uint32_t bi)
{
	int n = 0;
	if (preserve)
		out[n++] = STD_R0;
	out[n++] = LIS(0, target >> 16);
	out[n++] = ORI(0, target);
	out[n++] = MTCTR_R0;
	if (preserve)
		out[n++] = LD_R0;
	out[n++] = BCCTR(bo, bi, linked);
	return n;
}

static int copy_instruction(uint32_t *out, uint32_t address)
{
	const uint32_t insn = *(const uint32_t *)(uintptr_t)address;
	const uint32_t opcode = insn >> 26;
	if ((opcode != 16 && opcode != 18) || (insn & 2)) {
		out[0] = insn;
		return 1;
	}
	const int bits = opcode == 18 ? 26 : 16;
	int32_t offset = (int32_t)(insn & (((1u << bits) - 1) & ~3u));
	if (offset & (1 << (bits - 1)))
		offset -= 1 << bits;
	const uint32_t bo = opcode == 18 ? 20 : (insn >> 21) & 31;
	const uint32_t bi = opcode == 18 ? 0 : (insn >> 16) & 31;
	return far_branch(out, address + (uint32_t)offset, (int)(insn & 1), true, bo, bi);
}

// Desvia source para target e devolve o trampolim que chama a original.
static void *hook(uint32_t source, uint32_t target)
{
	uint32_t *const trampoline = &tramp_area[tramp_used];
	for (int i = 0; i < 4; i++)
		tramp_used += (uint32_t)copy_instruction(&tramp_area[tramp_used], source + 4u * (uint32_t)i);
	tramp_used += (uint32_t)far_branch(&tramp_area[tramp_used], source + 16, 0, true, 20, 0);
	flush_code(trampoline, (uint32_t)((uint8_t *)&tramp_area[tramp_used] - (uint8_t *)trampoline));

	uint32_t jump[4];
	far_branch(jump, target, 0, false, 20, 0);
	for (int i = 0; i < 4; i++)
		patch32(source + 4u * (uint32_t)i, jump[i]);
	return trampoline;
}

// ---------------------------------------------------------------- utilidades

static void sleep_ms(uint32_t ms)
{
	const int64_t interval = -(int64_t)ms * 10000;
	KeDelayExecutionThread(0, 0, &interval);
}

// Converte ASCII e os acentos do portugues (UTF-8 de dois bytes) para UTF-16.
static void notify(const char *first, const char *second, const char *third)
{
	static uint16_t text[160];
	const char *parts[3] = { first, second, third };
	int n = 0;
	for (int i = 0; i < 3; i++)
		for (const uint8_t *p = (const uint8_t *)parts[i]; p && *p && n < 159; p++) {
			if ((*p & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
				text[n++] = (uint16_t)(((p[0] & 0x1F) << 6) | (p[1] & 0x3F));
				p++;
			} else {
				text[n++] = *p;
			}
		}
	text[n] = 0;
	XNotifyQueueUI(80, 0xFF, 1, text, NULL);
}

static int open_file(const char *path, uint32_t access, uint32_t disposition, HANDLE *file)
{
	const uint16_t length = (uint16_t)strlen(path);
	const ANSI_STRING name = { .length = length, .maximum_length = (uint16_t)(length + 1), .pointer = path };
	const OBJECT_ATTRIBUTES attributes = { .name = &name };
	IO_STATUS_BLOCK io;
	return NT_SUCCESS(NtCreateFile(file, access | SYNCHRONIZE, &attributes, &io, NULL, FILE_ATTRIBUTE_NORMAL,
		FILE_SHARE_READ, disposition, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE));
}

static char json_text[32 * 1024];
#define BAD_PATH "\\Device\\Harddisk0\\Partition1\\hiddriver.bad.json"
static bool json_was_bad; // o arquivo tinha erro ao carregar
static bool save_blocked; // e nao deu para guardar uma copia: nao sobrescrever

static bool write_file(const char *path, const char *data, uint32_t length)
{
	HANDLE file;
	IO_STATUS_BLOCK io;
	const uint64_t offset = 0;
	if (!open_file(path, GENERIC_WRITE, FILE_OVERWRITE_IF, &file))
		return false;
	const NTSTATUS status = NtWriteFile(file, 0, NULL, NULL, &io, data, length, &offset);
	NtClose(file);
	return NT_SUCCESS(status) && io.information == length;
}

static void load_maps(void)
{
	HANDLE file;
	IO_STATUS_BLOCK io;
	uint64_t offset = 0;
	if (!open_file(MAP_PATH, (uint32_t)GENERIC_READ, FILE_OPEN, &file))
		return;
	while (offset < sizeof json_text - 1) {
		if (!NT_SUCCESS(NtReadFile(file, 0, NULL, NULL, &io, json_text + offset,
				(uint32_t)(sizeof json_text - 1 - offset), &offset)) || !io.information)
			break;
		offset += io.information;
	}
	NtClose(file);
	json_text[offset] = 0;
	const int count = mapping_parse_json(json_text, dynamic_maps, MAP_MAX);
	if (count < 0) {
		xsdk_plugin_log("hiddriver.json com erro de sintaxe");
		json_was_bad = true;
		save_blocked = !write_file(BAD_PATH, json_text, (uint32_t)offset);
	} else
		dynamic_count = count;
}

static bool save_maps(void)
{
	const int length = save_blocked ? -1 : mapping_write_json(dynamic_maps, dynamic_count, json_text, sizeof json_text);
	if (length < 0 || !write_file(MAP_PATH, json_text, (uint32_t)length)) {
		xsdk_plugin_log("falha ao salvar hiddriver.json");
		return false;
	}
	return true;
}

static const Mapping *find_map(uint16_t vid, uint16_t pid)
{
	for (int i = 0; i < dynamic_count; i++)
		if (dynamic_maps[i].vid == vid && dynamic_maps[i].pid == pid)
			return &dynamic_maps[i];
	return mapping_static(vid, pid);
}

// ---------------------------------------------------------------- transferencias USB

static uint16_t swap16(uint16_t v) { return (uint16_t)((v >> 8) | (v << 8)); }

static Slot *slot_of(const Extension *ext);

static void transfer_finished(Slot *s)
{
	if (s->pending_transfers)
		s->pending_transfers--;
	if (s->removing && !s->pending_transfers) {
		s->device = NULL;
		s->used = false;
	}
}

static int queue_transfer(Slot *s, void *transfer)
{
	s->pending_transfers++;
	return UsbdQueueAsyncTransfer(s->device, transfer);
}

static void send_control(Extension *ext, uint8_t type, uint8_t request, uint16_t value, uint16_t index,
	uint16_t length, void *data, uint32_t callback)
{
	UsbControlTrb *const c = &ext->control_trb;
	c->packet.request_type = type;
	c->packet.request = request;
	c->packet.value = swap16(value);
	c->packet.index = swap16(index);
	c->packet.length = swap16(length);
	c->trb.buffer = data;
	c->trb.length = length;
	c->trb.flags = 1;
	c->trb.callback = callback;
	c->trb.saved_endpoint = c->trb.endpoint;
	Slot *const s = slot_of(ext);
	if (s)
		(void)queue_transfer(s, c);
}

static int noop_complete(uint32_t handle, int status)
{
	(void)status;
	for (int i = 0; i < SLOTS; i++) {
		Slot *const s = &slots[i];
		if (s->used && (handle == ADDR(&s->dma->out_trb) || handle == ADDR(&s->dma->ext.control_trb))) {
			transfer_finished(s);
			break;
		}
	}
	return 0;
}

static void send_out(Slot *s, uint8_t *data, uint32_t length)
{
	UsbTrb *const t = &s->dma->out_trb;
	t->buffer = data;
	t->length = length;
	t->flags = 1;
	t->callback = ADDR(noop_complete);
	t->saved_endpoint = t->endpoint;
	(void)queue_transfer(s, t);
}

static Slot *slot_of(const Extension *ext)
{
	for (int i = 0; i < SLOTS; i++)
		if (slots[i].used && &slots[i].dma->ext == ext)
			return &slots[i];
	return NULL;
}

// Switch Pro: o descritor dele nao corresponde aos dados, entao o relatorio e lido a mao.
static int16_t stick(uint32_t raw)
{
	if (raw < 500)
		raw = 500;
	if (raw > 3500)
		raw = 3500;
	if (raw >= 2000)
		return (int16_t)((int32_t)(raw - 2000) * 32767 / 1500);
	return (int16_t)((int32_t)(2000 - raw) * -32768 / 1500);
}

static uint32_t pressed_from_bits(uint32_t bits)
{
	uint32_t count = 0, first = 0, second = 0;
	for (unsigned i = 0; i < 32; i++) {
		if (!(bits >> i & 1))
			continue;
		if (count == 0)
			first = i;
		else if (count == 1)
			second = i;
		count++;
	}
	return (count << 16) | (first << 8) | second;
}

static bool beyond(int16_t value, int limit)
{
	return value > limit || value < -limit;
}

// Analogicos so contam nos controles com layout conhecido: num generico um eixo pode
// repousar no extremo e dispararia o remapeamento em toda conexao.
static bool any_input(const Slot *s, const Report *r, uint32_t pressed)
{
	if ((pressed >> 16) || (r->has_hat && r->hat != HAT_NEUTRAL))
		return true;
	if (!mapping_static(s->vid, s->pid))
		return false;
	return beyond(r->axis[AXIS_X], 22000) || beyond(r->axis[AXIS_Y], 22000) || beyond(r->axis[AXIS_Z], 22000) ||
		beyond(r->axis[AXIS_RZ], 22000) || r->axis[AXIS_RX] > 190 || r->axis[AXIS_RY] > 190;
}

static void read_switch_pro(const uint8_t *p, Report *r)
{
	const uint32_t b1 = p[2] | ((uint32_t)p[3] << 8), b2 = p[4];
	const uint8_t *const l = p + 5, *const rs = p + 8;
	r->axis[AXIS_X] = stick(l[0] | ((l[1] & 0x0Fu) << 8));
	r->axis[AXIS_Y] = stick((l[1] >> 4) | ((uint32_t)l[2] << 4));
	r->axis[AXIS_Z] = stick(rs[0] | ((rs[1] & 0x0Fu) << 8));
	r->axis[AXIS_RZ] = stick((rs[1] >> 4) | ((uint32_t)rs[2] << 4));
	static const struct { uint16_t mask; uint8_t from_b2, field; } bits[] = {
		{ 1 << 2, 0, BTN_A }, { 1 << 3, 0, BTN_B }, { 1 << 0, 0, BTN_X }, { 1 << 1, 0, BTN_Y },
		{ 1 << 6, 0, BTN_RB }, { 1 << 6, 1, BTN_LB }, { 1 << 7, 0, BTN_RT }, { 1 << 7, 1, BTN_LT },
		{ 1 << 10, 0, BTN_R3 }, { 1 << 11, 0, BTN_L3 }, { 1 << 9, 0, BTN_START }, { 1 << 8, 0, BTN_BACK },
		{ 1 << 12, 0, BTN_XBOX }, { 1 << 1, 1, BTN_UP }, { 1 << 0, 1, BTN_DOWN },
		{ 1 << 3, 1, BTN_LEFT }, { 1 << 2, 1, BTN_RIGHT },
	};
	for (size_t i = 0; i < sizeof bits / sizeof bits[0]; i++)
		r->btn[bits[i].field] = ((bits[i].from_b2 ? b2 : b1) & bits[i].mask) != 0;
}

static int interrupt_complete(uint32_t handle, int status)
{
	Extension *const ext = (Extension *)(uintptr_t)(handle - 4);
	Slot *const s = slot_of(ext);
	if (!s)
		return 0;
	const bool removing = s->removing;
	transfer_finished(s);
	if (removing || !ext->device || !ext->device->driver || ext->device->driver->cleanup_done)
		return 0;
	if (status != 0) {
		// Solta tudo. Insiste algumas vezes e depois desiste ate o controle ser reconectado.
		memset(&s->state, 0, sizeof s->state);
		s->input_held = false;
		s->raw_pressed = 0;
		if (mapping_slot == (int)(s - slots))
			mapping_pressed = 0;
		if (++s->usb_errors <= 5)
			return queue_transfer(s, &ext->interrupt_trb);
		DbgPrint("hiddriver: falha no relatorio USB %x; reconecte o controle\n", status);
		if (mapping_slot == (int)(s - slots))
			mapping_slot = -1;
		return 0;
	}
	s->usb_errors = 0;
	const bool nintendo = s->vid == 0x057E && s->pid == 0x2009;

	if (nintendo && s->nintendo == NIN_INITIAL) {
		uint8_t *const d = UsbdGetEndpointDescriptor(s->device, 0, 3, 0);
		if (!d || !NT_SUCCESS(UsbdOpenEndpoint(s->device, 3, d[2], (d[4] | (d[5] << 8)) & 0x7FF, d[6],
				&s->dma->out_trb.endpoint)))
			return -1;
		s->nintendo = NIN_HANDSHAKE;
		send_out(s, s->dma->nintendo_hello, 2);
	} else if (nintendo && s->nintendo == NIN_HANDSHAKE) {
		s->nintendo = NIN_DONE;
		send_out(s, s->dma->nintendo_hid_only, 2);
	}

	const uint8_t *payload = s->dma->report;
	uint32_t length = s->packet_size;
	if (s->info.uses_ids) {
		if (payload[0] != s->report_id || !length)
			return queue_transfer(s, &ext->interrupt_trb);
		payload++;
		length--;
	}

	Report r;
	memset(&r, 0, sizeof r);
	uint32_t pressed = 0;
	const Mapping *const map = s->map;
	if (nintendo) {
		if (length >= 11) {
			read_switch_pro(payload, &r);
			const uint32_t bits = (payload[2] | ((uint32_t)payload[3] << 8) | ((uint32_t)payload[4] << 16)) &
				0x00CF1FCFu;
			pressed = pressed_from_bits(bits);
			if (map && map != mapping_static(s->vid, s->pid))
				map_button_bits(map, bits, &r);
		}
	} else {
		pressed = hid_pressed(payload, length, &s->info, s->report_id);
		for (int a = 0; a < AXIS_COUNT; a++) {
			const HidField *f = hid_find(&s->info, 1, (uint16_t)(0x30 + a), s->report_id);
			uint32_t value;
			if (f && f->report_id == s->report_id && hid_value(payload, length, f, &value)) {
				s->raw_axis[a] = hid_scale(value, f);
				s->raw_axis_mask |= (uint8_t)(1u << a);
			}
		}
		if (map)
			hid_fill_report(payload, length, &s->info, s->report_id, map, &r);
	}
	s->raw_pressed = pressed;
	s->input_held = map && any_input(s, &r, pressed);
	if (mapping_slot == (int)(s - slots)) { // o assistente le os botoes; o jogo nao recebe nada
		mapping_pressed = pressed;
		if ((pressed >> 16) > (mapping_tapped >> 16))
			mapping_tapped = pressed;
		memset(&r, 0, sizeof r);
	}
	s->state = r;
	return queue_transfer(s, &ext->interrupt_trb);
}

static int control_complete(uint32_t handle, int status)
{
	Extension *const ext = (Extension *)(uintptr_t)(handle - 36);
	Slot *const s = slot_of(ext);
	if (!s)
		return status;
	const bool removing = s->removing;
	transfer_finished(s);
	if (removing)
		return 0;
	if (status != 0) {
		DbgPrint("hiddriver: transferencia de controle falhou %x\n", status);
		return status;
	}

	if (!s->getting_descriptor) { // SET_CONFIGURATION terminou: pede o descritor
		s->getting_descriptor = 1;
		send_control(ext, 0x81, 0x06, 0x2200, ext->interface_number, s->descriptor_length, s->dma->descriptor,
			ADDR(control_complete));
		return 0;
	}

	if (!hid_parse(s->dma->descriptor, s->descriptor_length, &s->info)) {
		DbgPrint("hiddriver: descritor HID invalido\n");
		return -1;
	}
	s->report_id = hid_gamepad_report_id(&s->info);

	uint8_t *const d = UsbdGetEndpointDescriptor(ext->device, 0, 3, 1);
	if (!d)
		return -1;
	const int max_packet = (d[4] | (d[5] << 8)) & 0x7FF;
	const NTSTATUS opened = UsbdOpenEndpoint(ext->device, 3, d[2], max_packet, d[6], &ext->interrupt_trb.endpoint);
	if (!NT_SUCCESS(opened))
		return opened;

	s->packet_size = (uint16_t)(max_packet < REPORT_MAX ? max_packet : REPORT_MAX);
	ext->interrupt_trb.saved_endpoint = ext->interrupt_trb.endpoint;
	ext->interrupt_trb.length = s->packet_size;
	ext->interrupt_trb.callback = ADDR(interrupt_complete);
	ext->interrupt_trb.buffer = s->dma->report;

	const uint32_t index = (uint32_t)(s - slots);
	uint8_t user = 0xFF;
	s->context = CONTEXT_BASE + index;
	XamUserBindDeviceCallback(0xA7553952u + index, s->context, 0, 0, &user);
	s->user_index = user;
	s->ready = true;

	if (s->vid == 0x054C && s->pid == 0x0268) // handshake do DualShock 3
		send_control(ext, 0x21, 0x09, 0x03F4, 0, 4, s->dma->ds3_start, ADDR(noop_complete));
	return queue_transfer(s, &ext->interrupt_trb);
}

// ---------------------------------------------------------------- conexao e remocao

static int (*original_add)(DeviceHandle *);
static int (*original_remove)(DeviceHandle *);

static int add_device(DeviceHandle *device)
{
	const uint8_t *const dev = UsbdGetDeviceDescriptor(device);
	const uint8_t *const itf = UsbdGetInterfaceDescriptor(device);
	const uint16_t vid = (uint16_t)(dev[8] | (dev[9] << 8));
	const uint16_t pid = (uint16_t)(dev[10] | (dev[11] << 8));
	(void)UsbdGetDeviceSpeed(device);

	if (itf[5] != 3 || itf[6] != 0 || itf[7] != 0)
		return original_add(device);
	const uint8_t *const hid = itf + itf[0];
	const uint32_t length = hid[7] | ((uint32_t)hid[8] << 8);
	if (hid[1] != 0x21 || !length || length > DESC_MAX)
		return original_add(device);

	Slot *s = NULL;
	for (int i = 0; i < SLOTS && !s; i++)
		if (!slots[i].used)
			s = &slots[i];
	// Se o USB nunca devolver uma transferencia, a vaga desconectada e reaproveitada mesmo assim.
	for (int i = 0; i < SLOTS && !s; i++)
		if (slots[i].removing)
			s = &slots[i];
	if (!s)
		return original_add(device);

	Dma *const dma = s->dma;
	const uint32_t generation = s->generation + 1;
	memset(s, 0, sizeof *s);
	memset(dma, 0, sizeof *dma);
	s->dma = dma;
	s->generation = generation;
	s->device = device;
	s->vid = vid;
	s->pid = pid;
	s->descriptor_length = (uint16_t)length;
	s->map = find_map(vid, pid);
	static const uint8_t ds3[4] = { 0x42, 0x0C, 0x00, 0x00 };
	memcpy(dma->ds3_start, ds3, 4);
	dma->nintendo_hello[0] = dma->nintendo_hid_only[0] = 0x80;
	dma->nintendo_hello[1] = 0x02;
	dma->nintendo_hid_only[1] = 0x04;

	Extension *const ext = &dma->ext;
	ext->device = device;
	ext->interface_number = itf[2];
	ext->interrupt_trb.flags = 1;
	s->used = true;
	device->driver = ext;

	UsbdAddDeviceComplete(device, 0);
	const NTSTATUS status = UsbdOpenDefaultEndpoint(device, &ext->control_trb.trb.endpoint);
	if (!NT_SUCCESS(status))
		return status;
	send_control(ext, 0x00, 0x09, 1, 0, 0, NULL, ADDR(control_complete));
	return 0;
}

static int remove_device(DeviceHandle *device)
{
	for (int i = 0; i < SLOTS; i++) {
		Slot *const s = &slots[i];
		if (!s->used || s->removing || s->device != device)
			continue;
		if (mapping_slot == i)
			mapping_slot = -1;
		s->dma->ext.cleanup_done = 1;
		s->ready = false;
		s->removing = true;
		device->driver = NULL;
		XamUserBindDeviceCallback(0xA7553952u + (uint32_t)i, CONTEXT_BASE + (uint32_t)i, 0, 1, NULL);
		if (!s->pending_transfers) {
			s->device = NULL;
			s->used = false;
		}
		return 0;
	}
	return original_remove(device);
}

// ---------------------------------------------------------------- hooks de XInput

typedef struct {
	uint16_t buttons;
	uint8_t left_trigger, right_trigger;
	int16_t lx, ly, rx, ry;
} Gamepad;

typedef struct { uint32_t packet; Gamepad pad; } State;

typedef struct {
	uint8_t type, subtype;
	uint16_t flags;
	Gamepad pad;
	uint16_t left_motor, right_motor;
	uint32_t unk[3];
} Capabilities;

static uint32_t (*original_set_state)(uint32_t, uint32_t, void *, uint8_t, uint8_t, uint8_t);
static uint32_t (*original_capabilities)(uint32_t, uint32_t, uint32_t, Capabilities *);
static int (*original_read_state)(uint32_t, uint32_t *, Gamepad *, int *);

static bool is_ours(uint32_t user)
{
	for (int i = 0; i < SLOTS; i++)
		if (slots[i].used && slots[i].ready && slots[i].user_index == user)
			return true;
	return false;
}

static uint32_t set_state_hook(uint32_t user, uint32_t flags, void *state, uint8_t amplitude, uint8_t frequency,
	uint8_t offset)
{
	const uint32_t status = original_set_state(user, flags, state, amplitude, frequency, offset);
	if ((user & 0xFF) == 0xFF)
		user = 0;
	return status == ERR_NOT_CONNECTED && is_ours(user) ? ERR_SUCCESS : status;
}

static uint32_t capabilities_hook(uint32_t unk, uint32_t user, uint32_t flags, Capabilities *out)
{
	const uint32_t status = original_capabilities(unk, user, flags, out);
	if ((user & 0xFF) == 0xFF)
		user = 0;
	if (!out || status != ERR_NOT_CONNECTED || !is_ours(user))
		return status;
	State state;
	memset(&state, 0, sizeof state);
	XamInputGetState(user, 1, (INPUT_STATE *)&state);
	out->type = 1;    // gamepad
	out->subtype = 1;
	out->flags = 0;
	out->pad = state.pad;
	out->left_motor = out->right_motor = 0;
	return ERR_SUCCESS;
}

static int read_state_hook(uint32_t context, uint32_t *packet, Gamepad *pad, int *unk)
{
	if (context < CONTEXT_BASE)
		return original_read_state(context, packet, pad, unk);
	if (!pad)
		return ERR_INVALID_PARAMETER;

	Slot *s = NULL;
	for (int i = 0; i < SLOTS && !s; i++)
		if (slots[i].used && slots[i].ready && slots[i].context == context)
			s = &slots[i];
	if (!s)
		return ERR_INVALID_PARAMETER;
	const Report r = s->state;

	if (r.btn[BTN_XBOX] && !s->guide_down)
		XamInputSendXenonButtonPress(s->user_index);
	s->guide_down = r.btn[BTN_XBOX] != 0;

	static const uint16_t xinput[BTN_COUNT] = {
		[BTN_A] = 0x1000, [BTN_B] = 0x2000, [BTN_X] = 0x4000, [BTN_Y] = 0x8000, [BTN_LB] = 0x0100,
		[BTN_RB] = 0x0200, [BTN_BACK] = 0x0020, [BTN_START] = 0x0010, [BTN_L3] = 0x0040, [BTN_R3] = 0x0080,
	};
	pad->buttons = 0; // o buffer de quem chama pode vir com botoes antigos
	for (int i = 0; i < BTN_COUNT; i++)
		if (r.btn[i])
			pad->buttons |= xinput[i];

	if (r.has_hat) {
		static const uint16_t hat[HAT_NEUTRAL + 1] = { 1, 1 | 8, 8, 2 | 8, 2, 2 | 4, 4, 1 | 4, 0 };
		pad->buttons |= hat[r.hat];
	} else {
		pad->buttons |= (r.btn[BTN_UP] ? 1 : 0) | (r.btn[BTN_DOWN] ? 2 : 0) | (r.btn[BTN_LEFT] ? 4 : 0) |
			(r.btn[BTN_RIGHT] ? 8 : 0);
	}

	pad->rx = r.axis[AXIS_Z];
	pad->ry = r.axis[AXIS_RZ];
	pad->lx = r.axis[AXIS_X];
	pad->ly = r.axis[AXIS_Y];
	// Como no original: o byte baixo do eixo e o valor do gatilho.
	pad->left_trigger = r.axis[AXIS_RX] ? (uint8_t)r.axis[AXIS_RX] : (r.btn[BTN_LT] ? 255 : 0);
	pad->right_trigger = r.axis[AXIS_RY] ? (uint8_t)r.axis[AXIS_RY] : (r.btn[BTN_RT] ? 255 : 0);

	if (packet)
		*packet = ++s->packet_number;
	if (unk)
		*unk = 0;
	return STATUS_OK;
}

// ---------------------------------------------------------------- assistente de mapeamento

static bool still_mapping(const Slot *s, uint32_t generation)
{
	return mapping_slot == (int)(s - slots) && s->generation == generation;
}

// Um botao = normal; dois juntos = combo; segurar 3 s = pular.
static void capture(Slot *s, uint32_t generation, const char *name, uint8_t field, Mapping *m)
{
	while (still_mapping(s, generation)) {
		Capture c = { 0, 0 };
		int result = CAPTURE_WAIT;
		while (still_mapping(s, generation) && (mapping_pressed >> 16))
			sleep_ms(50);
		mapping_tapped = 0;
		notify("Aperte ", name, " (2 botões = combo, segure 3 s para pular)");
		while (result == CAPTURE_WAIT && still_mapping(s, generation)) {
			// Um toque mais curto que o intervalo de leitura nao pode se perder.
			const uint32_t tapped = __atomic_exchange_n(&mapping_tapped, 0, __ATOMIC_RELAXED);
			const uint32_t now = mapping_pressed;
			result = capture_step(&c, (tapped >> 16) > (now >> 16) ? tapped : now);
			if (result == CAPTURE_DONE && mapping_uses(m, c.best)) { // aperto repetido: ignora
				c = (Capture){ 0, 0 };
				result = CAPTURE_WAIT;
			}
			sleep_ms(50);
		}
		if (result == CAPTURE_SKIP) {
			notify("Botão pulado", NULL, NULL);
			while (still_mapping(s, generation) && (mapping_pressed >> 16))
				sleep_ms(50);
			return;
		}
		if (result == CAPTURE_DONE) {
			ButtonMap *const b = &m->buttons[m->button_count++];
			b->idx = (uint8_t)(c.best >> 8);
			b->idx2 = (c.best >> 16) == 2 ? (uint8_t)((c.best & 0xFF) + 1) : 0;
			b->field = field;
			sleep_ms(2000); // deixa o aviso sair da tela antes do proximo
			return;
		}
		if (result == CAPTURE_TOO_MANY) {
			notify("Use no máximo 2 botões, tente de novo", NULL, NULL);
			sleep_ms(1500);
		}
	}
}

// Pergunta analogicos e gatilhos. Um passo pulado mantem o que ja havia. Devolve quantos foram lidos.
static int capture_axes(Slot *s, uint32_t generation, Mapping *m)
{
	static const struct { const char *name; uint8_t field; } steps[] = {
		{ "analógico esquerdo para a direita", AXIS_X }, { "analógico esquerdo para cima", AXIS_Y },
		{ "analógico direito para a direita", AXIS_Z }, { "analógico direito para cima", AXIS_RZ },
		{ "gatilho esquerdo", AXIS_RX }, { "gatilho direito", AXIS_RY },
	};
	int16_t baseline[AXIS_COUNT], current[AXIS_COUNT];
	notify("Solte os analógicos e gatilhos", NULL, NULL);
	sleep_ms(2000);
	for (int i = 0; i < AXIS_COUNT; i++)
		baseline[i] = s->raw_axis[i];
	const uint8_t available = s->raw_axis_mask;
	uint8_t used = 0;
	int count = 0;
	for (size_t step = 0; step < sizeof steps / sizeof steps[0] && still_mapping(s, generation); step++) {
		if (!(available & (uint8_t)~used))
			break;
		notify("Mova o ", steps[step].name, " (segure um botão 3 s para pular)");
		int source = -1;
		unsigned held = 0;
		bool invert = false;
		while (still_mapping(s, generation) && source < 0 && held < 60) {
			for (int i = 0; i < AXIS_COUNT; i++)
				current[i] = s->raw_axis[i];
			source = axis_capture_detect(baseline, current, available, used, &invert);
			held = (mapping_pressed >> 16) ? held + 1 : 0;
			sleep_ms(50);
		}
		if (!still_mapping(s, generation))
			break;
		if (source >= 0) {
			used |= (uint8_t)(1u << source);
			mapping_set_axis(m, source, steps[step].field, invert, baseline[source]);
			count++;
			notify("Solte o ", steps[step].name, NULL);
		} else {
			notify("Passo pulado", NULL, NULL);
		}
		while (still_mapping(s, generation) && ((mapping_pressed >> 16) ||
				(source >= 0 && (s->raw_axis[source] - baseline[source] > 6000 ||
					baseline[source] - s->raw_axis[source] > 6000))))
			sleep_ms(50);
		sleep_ms(2000);
	}
	return count;
}

static bool analog_trigger(const Slot *s, const Mapping *m, uint8_t field)
{
	for (int i = 0; i < m->axis_count; i++)
		if (m->axes[i].field == field)
			return (s->raw_axis_mask >> (m->axes[i].usage - 0x30u)) & 1;
	return false;
}

static void run_assistant(Slot *s)
{
	const uint32_t generation = s->generation;
	static const struct { const char *name; uint8_t field; } steps[] = {
		{ "A", BTN_A }, { "B", BTN_B }, { "X", BTN_X }, { "Y", BTN_Y }, { "LB", BTN_LB }, { "RB", BTN_RB },
		{ "Back", BTN_BACK }, { "Start", BTN_START }, { "clique do analógico esquerdo", BTN_L3 },
		{ "clique do analógico direito", BTN_R3 }, { "Xbox", BTN_XBOX }, { "LT", BTN_LT }, { "RT", BTN_RT },
		{ "direcional esquerda", BTN_LEFT }, { "direcional direita", BTN_RIGHT }, { "direcional cima", BTN_UP },
		{ "direcional baixo", BTN_DOWN },
	};
	// No Switch Pro o descritor nao descreve os dados: gatilhos e direcional sao botoes.
	const bool nintendo = s->vid == 0x057E && s->pid == 0x2009;
	const bool has_hat = !nintendo && hid_find_hat(&s->info, s->report_id) != NULL;

	static Mapping m;
	memset(&m, 0, sizeof m);
	m.vid = s->vid;
	m.pid = s->pid;
	// Parte do que ja funciona; os passos de eixo so substituem o que for lido.
	const Mapping *const previous = s->map;
	if (previous) {
		m.invert = previous->invert;
		m.axis_count = previous->axis_count;
		memcpy(m.axes, previous->axes, sizeof m.axes);
		memcpy(m.center, previous->center, sizeof m.center);
		memcpy(m.deadzone, previous->deadzone, sizeof m.deadzone);
	} else {
		m.invert = (1u << AXIS_Y) | (1u << AXIS_RZ);
		for (int a = 0; a < AXIS_COUNT; a++) {
			m.axes[a].usage = (uint16_t)(0x30 + a);
			m.axes[a].field = (uint8_t)a;
		}
		m.axis_count = AXIS_COUNT;
	}

	mapping_pressed = s->raw_pressed;
	mapping_slot = (int)(s - slots);
	notify(s->map ? "Remapeando: solte todos os botões" : "Controle desconhecido. Iniciando o mapeamento...",
		NULL, NULL);
	sleep_ms(1500);
	// O aperto que abriu o assistente nao pode virar o primeiro botao mapeado.
	while (still_mapping(s, generation) && ((mapping_pressed >> 16) || s->input_held))
		sleep_ms(50);

	// Os analogicos do Switch Pro sao lidos a parte e nao usam o mapa.
	const int axes_read = nintendo ? 0 : capture_axes(s, generation, &m);
	for (size_t i = 0; i < sizeof steps / sizeof steps[0]; i++) {
		const uint8_t f = steps[i].field;
		if (!nintendo && ((f == BTN_LT && analog_trigger(s, &m, AXIS_RX)) ||
				(f == BTN_RT && analog_trigger(s, &m, AXIS_RY))))
			continue; // gatilhos analogicos
		if (f >= BTN_LEFT && has_hat)
			continue;
		capture(s, generation, steps[i].name, f, &m);
	}
	if (!still_mapping(s, generation))
		return;
	if (!m.button_count && axes_read && previous) { // so os eixos foram refeitos
		m.button_count = previous->button_count;
		memcpy(m.buttons, previous->buttons, sizeof m.buttons);
	}
	if (!m.button_count) { // tudo pulado: nao troca um mapeamento que funciona por um vazio
		mapping_slot = -1;
		notify("Nada mapeado, mantendo o mapeamento anterior", NULL, NULL);
		sleep_ms(1500);
		return;
	}

	// Sobrescreve a entrada do mesmo controle; o vetor e fixo, entao os ponteiros continuam validos.
	int at = 0;
	while (at < dynamic_count && (dynamic_maps[at].vid != m.vid || dynamic_maps[at].pid != m.pid))
		at++;
	if (at == MAP_MAX)
		at = MAP_MAX - 1;
	dynamic_maps[at] = m;
	if (at == dynamic_count)
		dynamic_count++;
	s->map = &dynamic_maps[at];
	mapping_slot = -1;
	if (save_maps())
		notify("Mapeamento concluído!", NULL, NULL);
	else
		notify("Mapeamento ativo, mas não foi salvo", NULL, NULL);
}

// ---------------------------------------------------------------- inicializacao

static void *resolve(HANDLE module, uint32_t ordinal)
{
	void *address = NULL;
	if (!NT_SUCCESS(XexGetProcedureAddress(module, ordinal, &address)))
		return NULL;
	return address;
}

#define RESOLVE(var, module, ordinal) \
	do { \
		var = (__typeof__(var))resolve(module, ordinal); \
		if (!var) { \
			xsdk_plugin_log("export %u nao encontrado", (unsigned)(ordinal)); \
			return false; \
		} \
	} while (0)

static bool resolve_all(HANDLE kernel, HANDLE xam, void **notification_patch)
{
	RESOLVE(UsbdGetDeviceDescriptor, kernel, 759);
	RESOLVE(UsbdGetEndpointDescriptor, kernel, 744);
	RESOLVE(UsbdAddDeviceComplete, kernel, 740);
	RESOLVE(UsbdOpenDefaultEndpoint, kernel, 746);
	RESOLVE(UsbdOpenEndpoint, kernel, 747);
	RESOLVE(UsbdGetDeviceSpeed, kernel, 742);
	RESOLVE(UsbdQueueAsyncTransfer, kernel, 748);
	RESOLVE(xinputd_read_state, kernel, 486);
	RESOLVE(HalSendSMCMessage, kernel, 41);
	RESOLVE(xam_get_capabilities, xam, 685);
	RESOLVE(xam_set_state, xam, 402);
	RESOLVE(XNotifyQueueUI, xam, 656);
	RESOLVE(XamInputSendXenonButtonPress, xam, 1286);
	RESOLVE(*notification_patch, xam, 1183);
	return true;
}

static bool tray_open(void)
{
	uint8_t in[16], out[16];
	memset(in, 0, sizeof in);
	memset(out, 0, sizeof out);
	in[0] = 0x0A;
	HalSendSMCMessage(in, out);
	return out[1] == 0x60;
}

static bool start(void)
{
	if (XboxKrnlVersion->build != 17559 && XboxKrnlVersion->build != 17489) {
		xsdk_plugin_log("dashboard %u nao suportado", XboxKrnlVersion->build);
		return false;
	}
	HANDLE kernel, xam;
	void *patch = NULL;
	if (XexGetModuleHandle("xboxkrnl.exe", &kernel) || XexGetModuleHandle("xam.xex", &xam) ||
		!resolve_all(kernel, xam, &patch) || tray_open())
		return false;

	for (int i = 0; i < SLOTS; i++) {
		slots[i].dma = MmAllocatePhysicalMemoryEx(0, sizeof(Dma), PAGE_READWRITE, 0, 0xFFFFFFFFu, 0);
		if (!slots[i].dma)
			return false;
	}
	load_maps();

	const bool devkit = *(volatile uint32_t *)0x8010D334u == 0;
	uint32_t add_address, remove_address, page_variable;
	MmSetAddressProtect(tramp_area, 4096, PAGE_RWX);

	if (devkit) {
		UsbdGetInterfaceDescriptor = (__typeof__(UsbdGetInterfaceDescriptor))0x8010D2D0u;
		XamUserBindDeviceCallback = (__typeof__(XamUserBindDeviceCallback))0x817A34B8u;
		UsbdPowerDownNotification = (__typeof__(UsbdPowerDownNotification))0x8010E140u;
		UsbdDriverEntry = (__typeof__(UsbdDriverEntry))0x8010DE48u;
		patch32(0x80116298u, 0x48000018u); // tira bugchecks para reiniciar o driver USB
		patch32(0x801132A4u, 0x48000018u);
		patch32(0x8010E04Cu, 0x60000000u); // evita registrar os handlers duas vezes
		patch32(0x8010E05Cu, 0x60000000u);
		*(volatile uint16_t *)0x8176A7C6u = 80; // tipo de notificacao
		*(volatile uint16_t *)0x8176A7CAu = 1500;
		flush_code((void *)0x8176A7C4u, 8);
		page_variable = 0x8020A9B8u;
		add_address = 0x8011AE38u;
		remove_address = 0x8011ADF8u;
	} else {
		UsbdGetInterfaceDescriptor = (__typeof__(UsbdGetInterfaceDescriptor))0x800D8500u;
		XamUserBindDeviceCallback = (__typeof__(XamUserBindDeviceCallback))0x816D9060u;
		UsbdPowerDownNotification = (__typeof__(UsbdPowerDownNotification))0x800D8FC8u;
		UsbdDriverEntry = (__typeof__(UsbdDriverEntry))0x800D8D08u;
		patch32(0x800E05E4u, 0x48000018u);
		patch32(0x800DD8E0u, 0x48000018u);
		patch32(0x800D8F00u, 0x60000000u);
		patch32(0x800D8EF0u, 0x60000000u);
		*(volatile uint16_t *)0x816AB7A6u = 80;
		*(volatile uint16_t *)0x816AB7AAu = 1500;
		flush_code((void *)0x816AB7A4u, 8);
		page_variable = 0x801A8098u;
		add_address = 0x800E4D68u;
		remove_address = 0x800E4D28u;
	}

	// Notificacoes sem JRPC2.
	volatile uint16_t *const branch = (volatile uint16_t *)((uint8_t *)patch + 48);
	if (*branch == 0x409A) {
		*branch = 0x4800;
		flush_code((uint8_t *)patch + 48, 2);
	}

	xsdk_plugin_log("instalando hooks");
	original_add = (__typeof__(original_add))hook(add_address, ADDR(add_device));
	original_remove = (__typeof__(original_remove))hook(remove_address, ADDR(remove_device));
	original_capabilities =
		(__typeof__(original_capabilities))hook(ADDR(xam_get_capabilities), ADDR(capabilities_hook));
	original_set_state = (__typeof__(original_set_state))hook(ADDR(xam_set_state), ADDR(set_state_hook));
	original_read_state = (__typeof__(original_read_state))hook(ADDR(xinputd_read_state), ADDR(read_state_hook));

	// Reinicia o USB para os controles ja conectados serem enumerados de novo.
	UsbdPowerDownNotification();
	MmFreePhysicalMemory(0, *(void **)(uintptr_t)page_variable);
	UsbdDriverEntry();
	return true;
}

void plugin_main(HANDLE module)
{
	(void)module;
	xsdk_plugin_log_open(LOG_PATH);
	xsdk_plugin_log("hiddriver (xsdk) iniciando");
	if (!start()) {
		xsdk_plugin_log("nao iniciou");
		return; // descarrega o plugin
	}
	xsdk_plugin_log("hooks instalados");
	if (json_was_bad)
		notify(save_blocked ? "hiddriver.json com erro: nada será salvo até corrigir"
			: "hiddriver.json com erro: cópia salva em hiddriver.bad.json", NULL, NULL);

	// Nunca retorna: os hooks apontam para este modulo.
	for (;;) {
		for (int i = 0; i < SLOTS; i++) {
			Slot *const s = &slots[i];
			if (!s->used || !s->ready)
				continue;
			if (!s->map)
				run_assistant(s);
			else if (hold_step(&s->hold, s->input_held))
				run_assistant(s);
		}
		sleep_ms(100);
	}
}
