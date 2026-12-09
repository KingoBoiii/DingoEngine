#include <DingoNet/BuildInfo.h>

static_assert(DN_VERSION_MAJOR == DE_DINGONET_PIN_MAJOR && DN_VERSION_MINOR == DE_DINGONET_PIN_MINOR && DN_VERSION_PATCH == DE_DINGONET_PIN_PATCH,
	"vendor/DingoNet does not hold the DingoNet version in modules/Networking/DingoNet.pin: run scripts/fetch-dingonet");
