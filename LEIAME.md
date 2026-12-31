# hiddriver para xsdk (experimental)

Porte do hiddriver360 para um plugin em C do xsdk, com combo de 2 botões no assistente.

**Estado:** a lógica (parser HID, JSON, botões e combo) passou no `test.c` no PC.
O `main.c` passou só na checagem de sintaxe do gcc do PC. O `.xex` nunca foi gerado nem testado no console.

## Compilar (Debian)

```bash
cd ~/xsdk && git pull
make -j$(nproc) build/libxsdk.a build/libxsdk_plugin.a
cd ~/hiddriver-xsdk
cmake -S . -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE=$HOME/xsdk/cmake/xsdk.cmake
cmake --build build
```

Saída: `build/hiddriver.xex`.

## Testar no console

1. Na primeira vez, carregue o plugin com o console já ligado, **não** pelo `launch.ini`.
   Se travar, basta reiniciar.
2. Veja `hiddriver.log` na raiz do HD.
3. Só depois de funcionar, adicione ao `launch.ini`.

## Riscos conhecidos

- O suporte a plugins do xsdk está marcado no guia dele como ainda não verificado no console.
- Os hooks precisam escrever numa página de código do próprio plugin (`MmSetAddressProtect`).
  Se o console recusar, o travamento vem logo após a linha "instalando hooks" do log.
- Os endereços fixos valem só para os dashboards 17559 e 17489, como no original.

Original: EinTim23 (hiddriver360), Detours de iMoD1998, parser derivado da LUFA. Licença em `LICENSE`.
