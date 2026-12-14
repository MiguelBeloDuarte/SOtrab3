cmake_minimum_required(VERSION 3.25)
project(OSSIM C)

set(CMAKE_C_STANDARD 11)

add_compile_options(-Wall -Wextra -Wno-unused-parameter)

# TP3: o simulador é multi-thread (pthreads)
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)

add_executable(ossim
        ossim.c             # main: argumentos, lançamento e fim das threads
        core_worker.c       # thread de cada CORE
        command_worker.c    # thread que recebe os pedidos (check_new_commands)
        block_worker.c      # thread dos bloqueios (check_blocked_queue)
        sim.c               # funções comuns às threads
        scheduler.c         # ready_queue + FIFO / RR / MLFQ
        virtmem.c           # memória virtual + vm_lock
        queue.c)            # filas, relógio, sockets
target_link_libraries(ossim PRIVATE Threads::Threads)

add_executable(application application.c burst_queue.c)

# ---------------------------------------------------------------------------
# Alvo "archive": cria build/entrega.zip com todos os ficheiros necessarios
# para compilar e correr o projeto (fontes, cabecalhos, CMakeLists, scripts
# e ficheiros de cenario). E este zip que os alunos devem entregar.
#
#   cmake -S . -B build
#   cmake --build build --target archive     # -> build/entrega.zip
#
# O nome e a pasta do zip sao configuraveis:
#
#   cmake -S . -B build -DOSSIM_ARCHIVE_NAME=outro.zip -DOSSIM_ARCHIVE_DIR=/tmp
# ---------------------------------------------------------------------------

set(OSSIM_ARCHIVE_NAME "entrega.zip" CACHE STRING "Nome do ficheiro criado pelo alvo archive")
set(OSSIM_ARCHIVE_DIR "${CMAKE_BINARY_DIR}" CACHE PATH "Pasta onde o alvo archive cria o zip")

file(GLOB OSSIM_ARCHIVE_ROOT CONFIGURE_DEPENDS RELATIVE "${CMAKE_SOURCE_DIR}"
        "${CMAKE_SOURCE_DIR}/*.c"
        "${CMAKE_SOURCE_DIR}/*.h"
        "${CMAKE_SOURCE_DIR}/*.csv"
        "${CMAKE_SOURCE_DIR}/*.sh"
        "${CMAKE_SOURCE_DIR}/*.md"
        "${CMAKE_SOURCE_DIR}/*.pdf")   # relatório (relatorio.pdf na raiz do projeto)

file(GLOB_RECURSE OSSIM_ARCHIVE_SCENARIOS CONFIGURE_DEPENDS RELATIVE "${CMAKE_SOURCE_DIR}"
        "${CMAKE_SOURCE_DIR}/scenarios/*"
        "${CMAKE_SOURCE_DIR}/resultados/*.csv"          # verifica_tp2.sh
        "${CMAKE_SOURCE_DIR}/resultados/*/tabela.txt")  # tabela.sh

add_custom_target(archive
        COMMAND ${CMAKE_COMMAND} -E make_directory "${OSSIM_ARCHIVE_DIR}"
        COMMAND ${CMAKE_COMMAND} -E tar cf "${OSSIM_ARCHIVE_DIR}/${OSSIM_ARCHIVE_NAME}" --format=zip --
        CMakeLists.txt
        ${OSSIM_ARCHIVE_ROOT}
        ${OSSIM_ARCHIVE_SCENARIOS}
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        COMMENT "A criar ${OSSIM_ARCHIVE_DIR}/${OSSIM_ARCHIVE_NAME}"
        VERBATIM)