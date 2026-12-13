#include "test_logic.hpp"
#include <cstdio>
#include <exception>

int g_logicFailures = 0;

int main() {
    std::printf("logic tests\n");
    testDayCycle();
    testMobPath();
    testMobMovement();
    testMobFloats();
    testMobSpawning();
    testMobDespawn();
    testMobPathRules();
    testMobCreeper();
    testMobChase();
    testMobEquipment();
    testEndSpikes();
    testLegacyRandom();
    testHangingPlacement();
    testEffectRules();
    testFishingBobber();
    testBrewingPotions();
    testProjectileRules();
    testEnchanting();
    testVillagers();
    testAnimals();
    testWeather();
    testSnowLayers();
    testSnowfall();
    testSnowMeltsInLight();
    testCauldrons();
    testPowderSnowCold();
    testDeathExperience();
    testDispensers();
    testXpOrbs();
    testDisplays();
    testModEntities();
    testParticles();
    testParticlePhysics();
    testParticleBatch();
    testParticleEmitters();
    testOverlays();
    testModPlayerClamp();
    testModInventory();
    testModWorldData();
    testModWorld();
    testModBlocks();
    testMapsAndBooks();
    testClientDataSurfaces();
    if (g_logicFailures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", g_logicFailures);
        return 1;
    }
    std::printf("all logic tests passed\n");
    return 0;
}
