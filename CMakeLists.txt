cmake_minimum_required(VERSION 3.25)
project(hiddriver C ASM)

add_library(hiddriver OBJECT main.c logic.c freestanding.c)
set_target_properties(hiddriver PROPERTIES C_STANDARD 17 C_EXTENSIONS ON)
target_compile_options(hiddriver PRIVATE -O2 -Wall -Wextra -fno-builtin)

# Endereco onde o plugin carrega; nenhum outro plugin pode usar a mesma faixa.
xsdk_add_plugin(hiddriver BASE 0x91700000)
