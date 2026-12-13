#pragma once

// The tests of the game's rules that need no game data and no graphics card: the clock, the mobs' brains, the portals. Each file has one function that test_logic.cpp calls.
#include <cstdio>

extern int g_logicFailures;

#define LCHECK(expr)                                                                      \
    do {                                                                                  \
        if (!(expr)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
            ++g_logicFailures;                                                            \
        }                                                                                 \
    } while (false)

void testDayCycle();
void testMobPath();
void testMobMovement();
void testMobFloats();
void testMobSpawning();
void testMobDespawn();
void testMobPathRules();
void testMobCreeper();
void testMobChase();
void testMobEquipment();
void testEndSpikes();
void testLegacyRandom();
void testHangingPlacement();
void testEffectRules();
void testFishingBobber();
void testBrewingPotions();
void testProjectileRules();
void testEnchanting();
void testVillagers();
void testAnimals();
void testWeather();
void testSnowLayers();
void testSnowfall();
void testSnowMeltsInLight();
void testCauldrons();
void testPowderSnowCold();
void testDeathExperience();
void testDispensers();
void testXpOrbs();
void testDisplays();
void testModEntities();
void testParticles();
void testParticlePhysics();
void testParticleBatch();
void testParticleEmitters();
void testOverlays();
void testModPlayerClamp();
void testModInventory();
void testModWorldData();
void testModWorld();
void testModBlocks();
void testMapsAndBooks();  // (the maps, the books and the crafter: test_logic_maps_books.cpp)
void testClientDataSurfaces();  // (the tags, a container's contents and the creative tabs: test_data_surfaces.cpp)
