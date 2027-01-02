target_sources(
    ${CORE_TARGET_NAME}
    PRIVATE appearance/mounts/mounts.cpp
            appearance/outfit/outfit.cpp
            appearance/attached_effects/attached_effects.cpp
            combat/combat.cpp
            combat/spell_cast.cpp
            combat/spell_formulas.cpp
            combat/spells.cpp
            conditions/condition.cpp
            conditions/condition_set.cpp
            conditions/effect_context.cpp
            conditions/effects/damage_effect.cpp
            conditions/effects/fear_effect.cpp
            conditions/effects/light_effect.cpp
            conditions/effects/look_effect.cpp
            conditions/effects/mana_shield_effect.cpp
            conditions/effects/modifier_effect.cpp
            conditions/effects/recovery_effects.cpp
            conditions/effects/speed_effect.cpp
            conditions/effects/state_effects.cpp
            conditions/player_conditions.cpp
            conditions/condition_protection.cpp
            conditions/monster_conditions.cpp
            creature.cpp
            interactions/chat/channel_presence.cpp
            interactions/chat/channel_script.cpp
            interactions/chat/chat.cpp
            interactions/chat/chat_channel.cpp
            monsters/monster.cpp
            monsters/monster_combat_intention.cpp
            monsters/monster_combat_intention.hpp
            monsters/monster_pathfinding.cpp
            monsters/monster_pathfinding.hpp
            monsters/monster_relevance.cpp
            monsters/monster_relevance.hpp
            monsters/monster_targeting.cpp
            monsters/monster_targeting.hpp
            monsters/monsters.cpp
            monsters/spawns/spawn_monster.cpp
            npcs/npc.cpp
            npcs/npcs.cpp
            npcs/spawns/spawn_npc.cpp
            players/animus_mastery/animus_mastery.cpp
            players/cast/cast_publisher.cpp
            players/grouping/familiars.cpp
            players/grouping/groups.cpp
            players/grouping/guild.cpp
            players/grouping/party.cpp
            players/imbuements/imbuements.cpp
            players/livestream/livestream.cpp
            players/management/ban.cpp
            players/management/waitlist.cpp
            players/storages/storages.cpp
            players/player.cpp
            players/components/player_achievement.cpp
            players/components/player_attached_effects.cpp
            players/components/player_badge.cpp
            players/components/player_cyclopedia.cpp
            players/components/player_forge_history.cpp
            players/components/player_storage.cpp
            players/components/player_title.cpp
            players/components/pvp/expert_pvp.cpp
            players/components/pvp/player_pvp.cpp
            players/components/wheel/player_wheel.cpp
            players/components/player_vip.cpp
            players/components/wheel/wheel_gems.cpp
            players/components/weapon_proficiency.cpp
            players/components/worn_item_bonus.cpp
            players/vocations/level_costs.cpp
            players/vocations/vocation.cpp
            players/bot/bot_engine_loader.cpp
            # BOT_TEST_HARNESS Phase 2: the audit sink lives in the MAIN binary (not the .so) so
            # its settings survive /cavebot reload; libbot_engine.so resolves it via -rdynamic.
            players/bot/bot_audit_sink.cpp
            # #50: objects that can outlive libbot_engine.so (dispatcher Tasks, Players) are
            # allocated here, so their shared_ptr control blocks use the executable's vtables.
            players/bot/bot_host.cpp
            players/vocations/vocation_reader.cpp
)

# ===========================================================================
# Bot engine ABI tag (#58)
# ===========================================================================
# The executable and libbot_engine.so must agree on every layout that crosses the
# dlopen boundary (IBotEngine's vtable, BotState, and every Player/Creature/Monster/Npc/
# Item/Container/Tile/Map/Condition/Combat/Vocation/Spell/... object the engine touches).
# Both targets embed the same tag; the loader reads the marker out of the .so FILE before
# dlopen and refuses a library whose tag differs (on reload the running engine is kept;
# at startup the server runs on without bots).
#
# Inputs: compiler id+version, global C++ flags, build type, target arch, and EVERY
# header under src/ except the engine-private ones (compiled only into the .so, so they
# cannot shift a layout the executable shares -- and excluding them keeps an
# engine-internal header edit a .so-only change). The tag is computed at BUILD time by
# cmake/BotEngineAbiTag.cmake, so a header edit re-runs only that script, not a CMake
# reconfigure (which re-runs vcpkg). Adding or removing a header does reconfigure, via
# the CONFIGURE_DEPENDS glob below -- the normal CMake price for a new file. The script
# normalises CRLF and rewrites the generated header only when the tag changes.
# Tag-the-contract design from dandpb/canary-bots-with-cast c000a82c7a.
file(GLOB_RECURSE BOT_ABI_HEADERS CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/*.hpp")
list(FILTER BOT_ABI_HEADERS EXCLUDE REGEX
     "/players/bot/(bot_engine_impl|bot_pathcore|bot_navdump|bot_zcore)[.]hpp$")
set(BOT_ABI_DIR "${CMAKE_CURRENT_BINARY_DIR}/bot_abi")
set(BOT_ABI_HEADER_OUT "${BOT_ABI_DIR}/bot_engine_abi_tag.hpp")
set(BOT_ABI_INPUTS "${BOT_ABI_DIR}/bot_abi_inputs.cmake")
set(BOT_ABI_TOOLCHAIN
    "${CMAKE_CXX_COMPILER_ID};${CMAKE_CXX_COMPILER_VERSION};${CMAKE_CXX_FLAGS};${CMAKE_BUILD_TYPE};${CANARY_TARGET_ARCH}")
# file(CONFIGURE) rewrites the inputs file only when its content changes, so a plain
# reconfigure does not force the tag script (or anything downstream) to re-run.
file(CONFIGURE
    OUTPUT "${BOT_ABI_INPUTS}"
    CONTENT "# Generated by src/creatures/CMakeLists.txt -- do not edit.
set(BOT_ABI_TOOLCHAIN [==[${BOT_ABI_TOOLCHAIN}]==])
set(BOT_ABI_ROOT [==[${CMAKE_SOURCE_DIR}/src]==])
set(BOT_ABI_HEADERS [==[${BOT_ABI_HEADERS}]==])
"
    @ONLY
)
add_custom_command(
    OUTPUT "${BOT_ABI_HEADER_OUT}"
    COMMAND ${CMAKE_COMMAND} "-DINPUTS=${BOT_ABI_INPUTS}" "-DOUTPUT=${BOT_ABI_HEADER_OUT}"
            -P "${CMAKE_SOURCE_DIR}/cmake/BotEngineAbiTag.cmake"
    DEPENDS ${BOT_ABI_HEADERS} "${BOT_ABI_INPUTS}" "${CMAKE_SOURCE_DIR}/cmake/BotEngineAbiTag.cmake"
    COMMENT "Computing bot engine ABI tag"
    VERBATIM
)
# The core target is created in src/, not here, so it cannot own the custom command's
# output. A custom target carries the rule; add_dependencies orders it before both
# consumers, and the compilers' depfiles recompile exactly the TUs that include the
# header (bot_engine_loader.cpp, bot_engine.cpp) when the tag changes.
add_custom_target(bot_engine_abi_tag DEPENDS "${BOT_ABI_HEADER_OUT}")
add_dependencies(${CORE_TARGET_NAME} bot_engine_abi_tag)
target_include_directories(${CORE_TARGET_NAME} PRIVATE "${BOT_ABI_DIR}")

# ===========================================================================
# Bot Engine shared library (hot-reloadable via dlopen)
# ===========================================================================
# The engine's 39 translation units. Shared by both platform branches below so the
# Windows and Linux builds can never drift to different source sets.
set(BOT_ENGINE_SOURCES
    players/bot/bot_engine.cpp   # lifecycle: registration, hibernation, persistence
    players/bot/bot_tick.cpp     # main tick, per-bot dispatch, virtual sim, floor changes
    players/bot/bot_combat.cpp   # combat, spells/AoE/runes, PvP realism, gang-PK
    players/bot/bot_debug.cpp    # debug stream: grid, event log, heartbeat, status text
    players/bot/bot_data.cpp     # DB/config loaders + static data: hunts, POIs, routes, equipment
    players/bot/bot_nav.cpp      # A* pool, pathcore adapter, nav + door helpers
    players/bot/bot_poi.cpp      # point-of-interest selection
    players/bot/bot_waypoint.cpp # unified waypoint following
    players/bot/bot_hunt.cpp     # hunt phase machine
    players/bot/bot_travel.cpp   # boat/carpet travel
    players/bot/bot_party.cpp    # party + autonomous party hunt
    players/bot/bot_chat.cpp     # chat subsystem
    players/bot/bot_liveness.cpp # hibernation/wake liveness
    players/bot/bot_command.cpp  # /cavebot admin + debug commands
    players/bot/bot_zgraph.cpp   # TRUE MULTI-FLOOR: portal graph + z-route planner
    players/bot/bot_supply.cpp   # potions, food, rune crafting, fishing
    players/bot/bot_house.cpp    # house visits: idle, hireling, locker, dummy training
    players/bot/bot_shrine.cpp   # reward / imbuing shrine idle
    players/bot/bot_event.cpp    # seasonal event strategies (A Piece of Cake, Halloween)
    players/bot/bot_boss.cpp     # boss raids: warzones 1-3 (kernel bot_bosscore.hpp)
    players/bot/bot_efficiency.cpp # how many of their turns bots use: hunts, teams, PvP, events, raids
    players/bot/bot_partyloot.cpp # team hunts of bots: everybody opens the bodies
    players/bot/bot_resident.cpp # residents of the starter islands
    players/bot/bot_roam.cpp     # ambient roam: off-screen staging + nearby wander
    players/bot/bot_csv.cpp      # BOT_CSV: tolerant CSV reader/writer + authored-data dump
    players/bot/bot_csvedit.cpp  # BOT_CSV: in-game CSV editors + file-reading viewers
    players/bot/bot_guild.cpp    # #78/#79 bot guilds: CSV, async reconcile, alliances as sides
    players/bot/bot_guild_assist.cpp # #80 guild assist: allies called, paced wakes, PZ wait, logout
    players/bot/bot_guild_player.cpp # #81 player guilds opt in: invite/accept/kick, guild chat presence
    players/bot/bot_spar.cpp     # #87 sparring outside depots
    players/bot/bot_recovery.cpp # #99 fruitless-fight + death-loop rules
    players/bot/bot_runaway.cpp  # targets that run away or hide: finish, switch, fight meter
    players/bot/bot_stranded.cpp # #171 stranded-bot recovery, dwell-spot safety, idle monster defense
    players/bot/bot_placeguard.cpp # #32 placement guards: boss/tp rooms, no-logout, dense spawns, Dawnport
    players/bot/bot_realism.cpp  # #102 realism: bed sleep (#27), disguised rescue teleports (#104)
    players/bot/bot_pvptest.cpp  # Expert PvP test drivers (rule matrix, forced hand/skull/step)
    players/bot/bot_learning.cpp # #30 passive spawn auto-claim, #96 learned danger zones
    players/bot/bot_verb.cpp     # #91 player command verbs: PM/party/panel, security ladder
    players/bot/bot_movement.cpp # #198 movement realism: path shape, U-turn hesitation, facing, place pauses
    players/bot/bot_monk.cpp     # #197 monk: harmony rotation, virtues, Serene telemetry, party monk
    players/bot/bot_inview.cpp   # #275 in-view guard: no bot pops in / vanishes on a watched screen
    players/bot/bot_wprank.cpp   # #6 per-waypoint pass/stuck/skip/teleport ranking ([WP_RANK], /cavebot wprank)
    players/bot/bot_trade.cpp    # #69/#70 player <-> bot trade window, price personality, player credit
    players/bot/bot_lfg.cpp      # #451 World Chat team-finding: 'lf ek, ed' -> party create ... near + PMs
    players/bot/bot_seasonhunt.cpp # #67 Nightmare Isles: hunts through a Mini World Change portal, picked only while it is open
)

if(UNIX)
    # BOT_NAV_REALISM Phase 11/12 (module split): the engine spans several translation
    # units that all link into this SINGLE shared library, so /cavebot reload is
    # unchanged. Shared includes/types/class declaration live in bot_engine_impl.hpp.
    add_library(bot_engine SHARED ${BOT_ENGINE_SOURCES})

    # Generated ABI tag header (#58) must exist before any engine TU compiles.
    add_dependencies(bot_engine bot_engine_abi_tag)

    # Same include directories as the main binary
    target_include_directories(bot_engine
        PRIVATE ${CMAKE_SOURCE_DIR}/src
                "${BOT_ABI_DIR}"
                ${BOOST_DI_INCLUDE_DIRS}
                ${LUAJIT_INCLUDE_DIRS}
                ${PARALLEL_HASHMAP_INCLUDE_DIRS}
                ${ATOMIC_QUEUE_INCLUDE_DIRS}
    )

    # Link against libraries directly used by bot_engine.cpp
    target_link_libraries(bot_engine
        PRIVATE fmt::fmt
                spdlog::spdlog
                unofficial::libmariadb
                absl::any
                absl::log
                absl::base
                ${LUAJIT_LIBRARIES}
    )

    # Disable LTO and unity build — the .so resolves engine symbols at runtime via -rdynamic
    set_target_properties(bot_engine PROPERTIES
        UNITY_BUILD OFF
        INTERPROCEDURAL_OPTIMIZATION OFF
        POSITION_INDEPENDENT_CODE ON
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )
    target_compile_options(bot_engine
        PRIVATE -fno-lto
                $<$<CXX_COMPILER_ID:GNU>:-fno-gnu-unique>
                $<$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>>:-O3 -march=${CANARY_TARGET_ARCH}>
    )
    target_link_options(bot_engine PRIVATE -fno-lto)
    # #50 review: the gate must not vanish silently. Without readelf there is no way to prove
    # the library unloads, so a Linux build without one fails at configure time.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_READELF)
        find_program(CMAKE_READELF NAMES readelf llvm-readelf)
        if(NOT CMAKE_READELF)
            message(FATAL_ERROR "readelf not found: it is required for the bot_engine symbol gate "
                                "(cmake/check_bot_engine_symbols.cmake, #50). Install binutils.")
        endif()
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_READELF)
        add_custom_command(TARGET bot_engine POST_BUILD
            COMMAND ${CMAKE_COMMAND} -DREADELF=${CMAKE_READELF} -DLIBRARY=$<TARGET_FILE:bot_engine>
                -P ${CMAKE_SOURCE_DIR}/cmake/check_bot_engine_symbols.cmake
            VERBATIM)
    endif()

    # Own precompiled header — do NOT reuse canary's.
    #
    # canary builds its PCH with -fpie (executable); this shared library compiles
    # -fPIC, so GCC rejects the reused PCH outright:
    #   "cmake_pch.hxx.gch: created and used with different settings of -fpie"
    # Every TU then re-parses the full include set. That cost was invisible while
    # the engine was one TU and became the dominant term at 11 (measured: 204s for
    # a bot_engine_impl.hpp touch).
    #
    # pch.hpp must stay in the list: USE_PRECOMPILED_HEADERS is what makes ~40
    # headers skip their own std includes, so defining it without pch.hpp in the
    # PCH would break the build.
    if(USE_PRECOMPILED_HEADER)
        target_precompile_headers(bot_engine
            PRIVATE ${CMAKE_SOURCE_DIR}/src/pch.hpp
                    players/bot/bot_engine_impl.hpp
        )
        target_compile_definitions(bot_engine PUBLIC USE_PRECOMPILED_HEADERS)
    endif()

    # Compiler warnings matching main target
    if(CMAKE_COMPILER_IS_GNUCXX)
        target_compile_options(bot_engine PRIVATE -Wno-deprecated-declarations)
    endif()

    target_compile_definitions(bot_engine
        PUBLIC $<$<CONFIG:Release>:NDEBUG> $<$<CONFIG:RelWithDebInfo>:NDEBUG>
    )

elseif(WIN32)
    # =======================================================================
    # Windows: STATIC library linked into canary.exe -- deliberately not a DLL.
    #
    # A hot-reloadable DLL is not merely harder here, it is unsound. The base
    # preset sets BUILD_STATIC_LIBRARY=ON, so setup_target() pins
    # MSVC_RUNTIME_LIBRARY to /MT (BaseConfig.cmake:407-415). A DLL would then
    # carry its OWN static CRT and heap, while IBotEngine passes std::string,
    # std::vector and std::shared_ptr<Player> across the boundary
    # (bot_engine_interface.hpp:491+) -- allocate in one CRT, free in the other,
    # and that is heap corruption rather than a link error. Making a DLL viable
    # would mean forcing /MD across the whole project and diverging from
    # upstream's static-CRT triplet: x64-windows-static-release since the 15.25
    # port (overlay cmake/triplets, VCPKG_CRT_LINKAGE static, release only), with
    # host triplet x64-windows; it was x64-windows-static before.
    #
    # Consequence, by design: no /cavebot reload on Windows. See the note on
    # BotEngineLoader::supportsHotReload(). Restarting a local dev server costs
    # seconds; hot-reload exists for the production host, where it does not.
    # =======================================================================
    add_library(bot_engine STATIC ${BOT_ENGINE_SOURCES})

    # Without this the target gets NEITHER cxx_std_23 (via project_options) NOR
    # the /MT runtime that the rest of the build uses. Omitting it fails first
    # with thousands of C++23 syntax errors and then, once that is fixed, with
    # LNK2038 runtime-library mismatches. It is not optional.
    setup_target(bot_engine)

    # bot_engine.cpp includes the generated ABI tag header (#58) for its marker and
    # botEngineAbiTag(). Nothing reads them across a library boundary here (one image),
    # but the header must still exist before the TU compiles -- same as the UNIX branch.
    add_dependencies(bot_engine bot_engine_abi_tag)

    target_include_directories(bot_engine
        PRIVATE ${CMAKE_SOURCE_DIR}/src
                "${BOT_ABI_DIR}"
                ${BOOST_DI_INCLUDE_DIRS}
                ${LUAJIT_INCLUDE_DIRS}
                ${PARALLEL_HASHMAP_INCLUDE_DIRS}
                ${ATOMIC_QUEUE_INCLUDE_DIRS}
    )

    target_link_libraries(bot_engine
        PRIVATE fmt::fmt
                spdlog::spdlog
                unofficial::libmariadb
                absl::any
                absl::log
                absl::base
                ${LUAJIT_LIBRARIES}
    )

    set_target_properties(bot_engine PROPERTIES
        UNITY_BUILD OFF
        INTERPROCEDURAL_OPTIMIZATION OFF
    )

    target_compile_options(bot_engine
        PRIVATE
            # /bigobj: unity is OFF here, so each TU carries the full 6.5k-line
            # bot_engine_impl.hpp plus pch.hpp. bot_tick.cpp (6.9k lines) exceeds
            # the 65,535-section COFF limit in Debug (/Od inlines nothing) and
            # fails with C1128. Costs nothing when not needed.
            /bigobj
            # /utf-8: NOT set anywhere else in the build. The engine's status and
            # log strings contain UTF-8 inside string literals (e.g. the em-dash in
            # bot_debug.cpp:296 "PARTY — following {}"); without this MSVC decodes
            # the source as the ANSI code page and every such string is mojibake.
            /utf-8
            # C4068: the five `#pragma GCC diagnostic` lines the engine uses to
            # quiet -Wunused-function on GCC. They are correct where they came
            # from and meaningless here; MSVC just cannot parse them.
            /wd4068
    )

    # PRIVATE, not PUBLIC as on the UNIX branch. Nothing links the .so there, so
    # the distinction is invisible; here canary_core DOES link this target, and
    # PUBLIC would push the engine's defines onto the whole core.
    if(USE_PRECOMPILED_HEADER)
        target_precompile_headers(bot_engine
            PRIVATE ${CMAKE_SOURCE_DIR}/src/pch.hpp
                    players/bot/bot_engine_impl.hpp
        )
        target_compile_definitions(bot_engine PRIVATE USE_PRECOMPILED_HEADERS)
    else()
        # USE_PRECOMPILED_HEADER=OFF (compiler-cache builds): same header
        # environment without /Yc /Yu, like the core (CanaryLib.cmake) and the UNIX branch.
        # Without the force-include the engine headers miss their std includes (C2039 'vector').
        target_compile_options(bot_engine PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:/FI${CMAKE_SOURCE_DIR}/src/pch.hpp>")
        target_compile_definitions(bot_engine PRIVATE USE_PRECOMPILED_HEADERS)
    endif()

    target_compile_definitions(bot_engine
        PRIVATE $<$<CONFIG:Release>:NDEBUG> $<$<CONFIG:RelWithDebInfo>:NDEBUG>
    )

    # bot_engine_loader.cpp lives in the core target (line 38 above) and calls
    # createBotEngine() directly on Windows, so core needs this archive. PUBLIC so
    # the dependency propagates to everything linking canary_core -- notably the
    # test executables (tests/CMakeLists.txt:49), which would otherwise fail
    # LNK2019 on the factory. MSVC's linker resolves the mutual reference between
    # the two archives without the ordering constraints GNU ld would impose.
    target_link_libraries(${CORE_TARGET_NAME} PUBLIC bot_engine)
endif()

# The player has extra fields in a build with unit tests (src/CMakeLists.txt defines BUILD_TESTS for
# canary_core). Without the same definition the engine would read the fields at the wrong places.
if(CANARY_BUILD_TESTS AND TARGET bot_engine)
    target_compile_definitions(bot_engine PRIVATE BUILD_TESTS)
endif()
