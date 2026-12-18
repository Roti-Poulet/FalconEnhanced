# Built only on request so ordinary builds stay fast:
#   cmake --build --preset check        (builds falcon_tests and runs it)
add_executable(falcon_tests EXCLUDE_FROM_ALL test_client.cpp test_client_core.cpp test_client_audio_zip_save.cpp test_client_options_world.cpp test_client_server_keys.cpp
    test_client_mesh_player.cpp test_client_player_world.cpp test_client_mods.cpp test_client_shaderpacks.cpp test_client_chat.cpp test_client_mod_packs.cpp)
target_link_libraries(falcon_tests PRIVATE falcon::core falcon_warnings)

add_test(NAME falcon_tests COMMAND falcon_tests)

# World generation (random sources, noise, density functions, chunk volumes): bit-exact checks against the game.
add_executable(falcon_worldgen_tests EXCLUDE_FROM_ALL test_worldgen.cpp test_worldgen_basics.cpp test_worldgen_noise_tables.cpp test_worldgen_router.cpp)
target_link_libraries(falcon_worldgen_tests PRIVATE falcon::core falcon_warnings)
if(MSVC)
    target_compile_options(falcon_worldgen_tests PRIVATE /fp:strict)  # the expected values are computed with float ops too
else()
    target_compile_options(falcon_worldgen_tests PRIVATE -ffp-contract=off)
endif()
add_test(NAME falcon_worldgen_tests COMMAND falcon_worldgen_tests)

# Biomes, aquifer, ore veins, surface rules and whole chunks, against the game's own output (seed 12345).
add_executable(falcon_worldgen_chunk_tests EXCLUDE_FROM_ALL test_worldgen_chunks.cpp test_worldgen_chunks_biomes.cpp test_worldgen_chunks_truth.cpp test_worldgen_chunks_primitives.cpp)
target_link_libraries(falcon_worldgen_chunk_tests PRIVATE falcon::core falcon_warnings)
target_compile_definitions(falcon_worldgen_chunk_tests PRIVATE FALCON_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
if(MSVC)
    target_compile_options(falcon_worldgen_chunk_tests PRIVATE /fp:strict)
else()
    target_compile_options(falcon_worldgen_chunk_tests PRIVATE -ffp-contract=off)
endif()
add_test(NAME falcon_worldgen_chunk_tests COMMAND falcon_worldgen_chunk_tests)

# Items, inventory, menu click rules, crafting recipes, creative tabs, item models (no OpenGL needed).
add_executable(falcon_item_tests EXCLUDE_FROM_ALL test_items.cpp test_items_menus.cpp test_items_recipes_real.cpp test_items_mod_content.cpp test_items_stations.cpp)
target_link_libraries(falcon_item_tests PRIVATE falcon::core falcon_warnings)
add_test(NAME falcon_item_tests COMMAND falcon_item_tests)

# Digging, loot, falling blocks, fire, TNT, redstone and the command tree, on the game's own data.
add_executable(falcon_world_tests EXCLUDE_FROM_ALL test_world_rules.cpp)
target_link_libraries(falcon_world_tests PRIVATE falcon::core falcon_warnings)
add_test(NAME falcon_world_tests COMMAND falcon_world_tests)

# The levels of detail: how the columns of a tile are meshed (no graphics card needed).
add_executable(falcon_lod_tests EXCLUDE_FROM_ALL test_lod.cpp)
target_link_libraries(falcon_lod_tests PRIVATE falcon::core falcon_warnings)
add_test(NAME falcon_lod_tests COMMAND falcon_lod_tests)

# The client log and the crash report (util/log.hpp).
add_executable(falcon_log_tests EXCLUDE_FROM_ALL test_log.cpp)
target_link_libraries(falcon_log_tests PRIVATE falcon::core falcon_warnings)
add_test(NAME falcon_log_tests COMMAND falcon_log_tests)

# The advancements: the tree read from data files made on the spot, laid out, and checked against what the player holds.
add_executable(falcon_advancement_tests EXCLUDE_FROM_ALL test_advancements.cpp)
target_link_libraries(falcon_advancement_tests PRIVATE falcon::core falcon_warnings)
add_test(NAME falcon_advancement_tests COMMAND falcon_advancement_tests)

# The game's rules that need no data and no graphics card: the clock, and what the mobs and the portals do.
add_executable(falcon_logic_tests EXCLUDE_FROM_ALL test_logic.cpp test_logic_day.cpp)
target_sources(falcon_logic_tests PRIVATE test_logic_mob.cpp)
target_sources(falcon_logic_tests PRIVATE test_logic_equipment.cpp)
target_sources(falcon_logic_tests PRIVATE test_logic_random.cpp)
target_sources(falcon_logic_tests PRIVATE test_logic_end.cpp)
target_sources(falcon_logic_tests PRIVATE test_logic_hanging.cpp)
target_sources(falcon_logic_tests PRIVATE test_logic_effects.cpp)
target_sources(falcon_logic_tests PRIVATE test_logic_fishing.cpp)
target_sources(falcon_logic_tests PRIVATE test_logic_potions.cpp)
target_sources(falcon_logic_tests PRIVATE test_logic_projectiles.cpp)
target_sources(falcon_logic_tests PRIVATE test_logic_enchanting.cpp)
target_sources(falcon_logic_tests PRIVATE test_logic_villagers.cpp)
target_sources(falcon_logic_tests PRIVATE test_logic_animals.cpp)
target_sources(falcon_logic_tests PRIVATE test_logic_weather.cpp)
target_sources(falcon_logic_tests PRIVATE test_logic_world_details.cpp)
target_sources(falcon_logic_tests PRIVATE test_logic_dispenser.cpp)
target_sources(falcon_logic_tests PRIVATE test_logic_xp_orbs.cpp)
target_sources(falcon_logic_tests PRIVATE test_logic_displays.cpp)
target_sources(falcon_logic_tests PRIVATE test_logic_mod_entities.cpp)
target_sources(falcon_logic_tests PRIVATE test_logic_particles.cpp)
target_sources(falcon_logic_tests PRIVATE test_logic_overlays.cpp)
target_sources(falcon_logic_tests PRIVATE test_logic_mod_player.cpp)
target_sources(falcon_logic_tests PRIVATE test_logic_mod_world.cpp)
target_sources(falcon_logic_tests PRIVATE test_logic_mod_blocks.cpp)
target_sources(falcon_logic_tests PRIVATE test_logic_maps_books.cpp)  # (the maps, the books, the lectern and the crafter)
target_sources(falcon_logic_tests PRIVATE test_data_surfaces.cpp)      # (the tags, a container's contents, the creative tabs)
target_link_libraries(falcon_logic_tests PRIVATE falcon::core falcon_warnings)
add_test(NAME falcon_logic_tests COMMAND falcon_logic_tests)

# The multiplayer protocol's data: the byte codec and item stacks as the network writes them.
add_executable(falcon_net_tests EXCLUDE_FROM_ALL test_net_protocol.cpp)
target_link_libraries(falcon_net_tests PRIVATE falcon::core falcon_warnings)
add_test(NAME falcon_net_tests COMMAND falcon_net_tests)

# Falcon's own mods (mods/wasm/): the manifest in a .wasm's custom section, the sandbox checks read from the bytes, and a whole mod the test builds from bytes that
# registers a block and a key, draws a HUD line, and is switched off and on again. No game data and no graphics card; the half that runs a module is skipped when the
# build has no WebAssembly runtime (-DFALCON_WASM_MODS=OFF).
add_executable(falcon_mod_tests EXCLUDE_FROM_ALL test_mods_wasm.cpp)
target_link_libraries(falcon_mod_tests PRIVATE falcon::base falcon_warnings)  # (falcon_base holds the mods and the runtime: no game code, no assets, no graphics card)
add_test(NAME falcon_mod_tests COMMAND falcon_mod_tests)

# A mod's own screens (game/mod_screens.hpp): every widget, the order the input is routed in, and a screen whose mod has been
# unloaded. No graphics card and no game data (the callbacks are what is checked, not what is drawn).
add_executable(falcon_mod_screen_tests EXCLUDE_FROM_ALL test_mod_screens.cpp)
target_link_libraries(falcon_mod_screen_tests PRIVATE falcon::core falcon_warnings)
add_test(NAME falcon_mod_screen_tests COMMAND falcon_mod_screen_tests)

add_custom_target(check
    COMMAND "${CMAKE_CTEST_COMMAND}" --output-on-failure
    DEPENDS falcon_tests falcon_worldgen_tests falcon_worldgen_chunk_tests falcon_item_tests falcon_world_tests falcon_net_tests falcon_lod_tests falcon_advancement_tests falcon_log_tests falcon_logic_tests falcon_jvm_tests falcon_mod_tests falcon_mod_screen_tests
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
    COMMENT "Running the unit tests"
    USES_TERMINAL
)

# The VM that runs a mod's start-up code (jvm/vm.hpp), on a mod the JDK compiled (jvm_mod/, built into data/jvm/vmtest.jar by jvm_mod/build.ps1).
add_executable(falcon_jvm_tests EXCLUDE_FROM_ALL test_jvm.cpp)
target_link_libraries(falcon_jvm_tests PRIVATE falcon::core falcon_warnings)
target_compile_definitions(falcon_jvm_tests PRIVATE FALCON_JVM_TEST_JAR="${CMAKE_CURRENT_SOURCE_DIR}/data/jvm/vmtest.jar")
target_compile_definitions(falcon_jvm_tests PRIVATE FALCON_JVM_CONTENT_JAR="${CMAKE_CURRENT_SOURCE_DIR}/data/jvm/vmcontent.jar")
add_test(NAME falcon_jvm_tests COMMAND falcon_jvm_tests)

# Runs the start-up code of mods through the VM (jvm/vm.hpp) and says what they did.
add_executable(falcon_jvm_run EXCLUDE_FROM_ALL ../tools/jvm_run.cpp)
target_link_libraries(falcon_jvm_run PRIVATE falcon::core falcon_warnings)

# A world folder without any screen (level.dat and session.lock, as Create New World writes them): for scripted runs that open a world with --play (the CI builds, the benchmarks).
add_executable(falcon_make_world EXCLUDE_FROM_ALL ../tools/make_world.cpp)
target_link_libraries(falcon_make_world PRIVATE falcon::core falcon_warnings)

# How far apart two pictures of a frame are (the Vulkan renderer against the OpenGL one in the CI build).
add_executable(falcon_image_diff EXCLUDE_FROM_ALL ../tools/image_diff.cpp)
target_link_libraries(falcon_image_diff PRIVATE falcon::core falcon_warnings)

# Which programs of an Iris shader pack preprocess and compile (a hidden GL context, no world).
add_executable(falcon_iris_check EXCLUDE_FROM_ALL ../tools/iris_check.cpp)
target_link_libraries(falcon_iris_check PRIVATE falcon::core falcon_warnings)

# The Vulkan shader twins, read back from their SPIR-V (no graphics card needed).
if(FALCON_VULKAN)
    add_executable(falcon_vulkan_tests EXCLUDE_FROM_ALL test_vulkan_shaders.cpp)
    target_link_libraries(falcon_vulkan_tests PRIVATE falcon::core falcon_warnings)
    add_test(NAME falcon_vulkan_tests COMMAND falcon_vulkan_tests)
    add_dependencies(check falcon_vulkan_tests)
endif()

# How fast chunks are made, and a hash of them (tools/bench_chunks.cpp): for making generation faster without changing a block.
add_executable(falcon_bench_chunks EXCLUDE_FROM_ALL ../tools/bench_chunks.cpp)
target_link_libraries(falcon_bench_chunks PRIVATE falcon::core falcon_warnings)

# What the Nether's and the End's generators make (a look at the terrain without starting the game): tools/dim_probe.cpp
add_executable(falcon_dim_probe EXCLUDE_FROM_ALL ../tools/dim_probe.cpp)
target_link_libraries(falcon_dim_probe PRIVATE falcon::core falcon_warnings)

# What a chunk decorates, step by step (world/features.hpp): tools/feature_probe.cpp. The tool that makes a disagreement with
# the game's own decoration a diff.
add_executable(falcon_feature_probe EXCLUDE_FROM_ALL ../tools/feature_probe.cpp)
target_link_libraries(falcon_feature_probe PRIVATE falcon::core falcon_warnings)

# Where a seed's strongholds are, and (later) what their pieces put down (tools/structure_probe.cpp): the port of
# ConcentricRingsStructurePlacement checked against a server's own /locate answer.
add_executable(falcon_structure_probe EXCLUDE_FROM_ALL ../tools/structure_probe.cpp)
target_link_libraries(falcon_structure_probe PRIVATE falcon::core falcon_warnings)

# The 1:1 terrain comparison: the chunks the real server wrote (tools/terrain/gen_reference.ps1) against Falcon's own, block for
# block, every difference attributed to the stage of the generator that made it (tools/terrain/compare.cpp).
add_executable(falcon_terrain_compare EXCLUDE_FROM_ALL ../tools/terrain/compare.cpp)
target_link_libraries(falcon_terrain_compare PRIVATE falcon::core falcon_warnings)
# It reads the region files itself, which means stb_image's zlib (stbi_zlib_decode_malloc).
target_include_directories(falcon_terrain_compare PRIVATE "${stb_image_SOURCE_DIR}")

# The statistics of one of the game's noises (see tools/terrain/noise_stats.cpp): mean and deviation, which every
# threshold in the data was calibrated against.
add_executable(falcon_noise_stats EXCLUDE_FROM_ALL ../tools/terrain/noise_stats.cpp)
target_link_libraries(falcon_noise_stats PRIVATE falcon::core falcon_warnings)

# One column of the Overworld's density function term by term (tools/terrain/density_probe.cpp): which term decides
# stone or air at a block, so a "the game has a cave here and we have rock" can be read as a term, not a guess.
add_executable(falcon_density_probe EXCLUDE_FROM_ALL ../tools/terrain/density_probe.cpp)
target_link_libraries(falcon_density_probe PRIVATE falcon::core falcon_warnings)

# The aquifer's cells (tools/terrain/aquifer_probe.cpp): centres, levels and the floodedness read at each centre, in the
# same form as tools/terrain/aquifer_oracle.java, for a "the game has air here and we have water" in a block that is not stone.
add_executable(falcon_aquifer_probe EXCLUDE_FROM_ALL ../tools/terrain/aquifer_probe.cpp)
target_link_libraries(falcon_aquifer_probe PRIVATE falcon::core falcon_warnings)

# The resource packs a server sends: the packets that carry them, the SHA-1 a download is checked by, and the pack stack they go on
# (no network and no graphics card).
add_executable(falcon_net_pack_tests EXCLUDE_FROM_ALL test_net_server_packs.cpp)
target_link_libraries(falcon_net_pack_tests PRIVATE falcon::core falcon_warnings)
add_test(NAME falcon_net_pack_tests COMMAND falcon_net_pack_tests)
add_dependencies(check falcon_net_pack_tests)
