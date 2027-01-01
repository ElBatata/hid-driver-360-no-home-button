# HidDriver 360 (XSDK Port)

Experimental on-console HID driver focused on providing third-party, non-XInput controller support to the Xbox 360 without dongles — ported from XDK to **XSDK** (C plugin).

## What works
- Supports both 17559 retail and 17489 devkit dashboards
- Reading controller input via USB
- Up to 4 concurrent controllers, in combination with original Xbox 360 controllers or without them
- Controllers are registered inside XAM and therefore fully recognized in the entire Xbox 360 user interface, Ring of Light will update accordingly, no original controllers are needed, etc.
- The controller works in all tested games

## Current limitations
- No rumble support

## Supported controllers
- DualShock 4 (PS4 controller)
- DualShock 4 Wireless Adapter (CUH-ZWA1E)
- DualSense (PS5 controller)
- DualSense Edge
- DualShock 3
- Nintendo Switch Pro controller
- Any USB HID compliant controller thanks to built-in mapping assistant :) (this excludes modern Xbox controllers like Xbox One and Xbox Series because Microsoft made them GIP only)

## How to use
1. Load plugin (either at runtime or at boot via your `launch.ini`)
2. Connect controllers via USB
3. Controllers with a built-in mapping will start working right away. For all other controllers that are USB HID compliant, a mapping assistant will be started that guides you through the process of mapping your controller.
4. Enjoy :)

## Remapear um controle

Conecte o controle (ou carregue o plugin com ele conectado) já segurando um botão, e mantenha por 6 segundos. O aperto precisa começar nos primeiros 5 segundos. Quando o aviso aparecer, solte tudo e siga o assistente. Se pular todos os passos, o mapeamento anterior é mantido.

Botões e direcional valem em qualquer controle; analógicos e gatilhos, nos controles com suporte embutido. Os analógicos não são remapeados. **Ainda não testado em console.**

---

## Mudanças Técnicas no Porte XSDK

- **Reescrita para C:** Todo o código em C++ (que utilizava vetores STL, manipulação de arquivos do C++ e RapidJSON pesado) foi convertido para C puro, otimizando o plugin para o ambiente XSDK e reescrevendo os hooks do sistema.
- **Compatibilidade:** O arquivo de configuração `hiddriver.json` permanece 100% compatível com o formato do projeto original.
- **Correção de Estabilidade:** O problema/risco de travamento ao mapear ou conectar um segundo controle foi corrigido.
- **Sistema de Logs:** Adicionado registro detalhado de depuração gravado em `hiddriver.log` na raiz do HD do console.

---

## Como Fazer o Build (XSDK Port)

Porte do `hiddriver360` para um plugin em C do **XSDK**, com combo de 2 botões no assistente.

**Estado:** A lógica (parser HID, JSON, botões e combo) passou no `test.c` no PC. O `main.c` passou na checagem de sintaxe do GCC do PC.

### Compilar (Debian / Linux)

```bash
cd ~/xsdk && git pull
make -j$(nproc) build/libxsdk.a build/libxsdk_plugin.a
cd ~/hid-driver-360-no-home-button
cmake -S . -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE=$HOME/xsdk/cmake/xsdk.cmake
cmake --build build
```

Saída gerada: `build/hiddriver.xex`.

### Testar no Console

1. Na primeira vez, carregue o plugin com o console já ligado, **não** pelo `launch.ini`. Se travar, basta reiniciar.
2. Verifique o arquivo `hiddriver.log` na raiz do HD.
3. Só depois de confirmar o funcionamento, adicione ao `launch.ini`.

### Riscos Conhecidos

- O suporte a plugins do XSDK está marcado no guia oficial como ainda não verificado no console.
- Os hooks precisam escrever numa página de código do próprio plugin (`MmSetAddressProtect`). Se o console recusar, o travamento ocorrerá logo após a linha "instalando hooks" do log.
- Os endereços fixos valem apenas para os dashboards 17559 e 17489, como no original.

---

## Showcase
https://github.com/user-attachments/assets/f090e5f4-538d-457f-8189-2c5b98579984

## Attributions & Credits
- [EinTim23](https://github.com/EinTim23/) for reverse engineering the Xbox 360's HID and controller implementation and implementing this driver (`hiddriver360`).
- [localcc](https://github.com/localcc/) for providing help about low level USB related questions and beaming the idea of doing this into my head.
- [Rapidjson](https://github.com/Tencent/rapidjson/) JSON library used to save/load user defined mappings.
- [Lufa](https://github.com/abcminiuser/lufa) HID report descriptor parser implementation used in hiddriver360 is derived from their implementation.
- [iMoD1998](https://github.com/iMoD1998) for creating the Detours library used in hiddriver360.
- [XSDK Project](https://github.com/XboxDev/xsdk) - Pela ferramenta e SDK de desenvolvimento modernos para Xbox 360 que possibilitaram este porte em C puro.
- Porte XSDK e melhorias por [Bat](https://github.com/ElBatata)
