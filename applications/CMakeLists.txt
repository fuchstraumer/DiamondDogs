ADD_SUBDIRECTORY(OceanFft)
# the offline cooker console; it links no RHI, and its CMake file checks that
ADD_SUBDIRECTORY(ContentCooker)
# the C++ and Lodestone port of the PlanetLab plate model
ADD_SUBDIRECTORY(PlanetGen)
# the planet viewer: planet data in, render output out (infrastructure only for now)
ADD_SUBDIRECTORY(PlanetView)
# the noise graph editor
ADD_SUBDIRECTORY(NoiseLab)
# the Verity offline asset CLI (zero RHI)
ADD_SUBDIRECTORY(VerityCli)
# minimal windowed Verity world sandbox
ADD_SUBDIRECTORY(Svarog)
