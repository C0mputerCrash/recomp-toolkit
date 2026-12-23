// The NetComEngine3 multiplayer library without a network. An engine can be created, a login
// fails, and every session, player and message list is empty.
#include "com.h"
#include "dx.h"
#include "../runtime/imports.h"
#include "../runtime/memory.h"

#include <iterator>

namespace {

void offline_zero(X86 *c) {
    set_eax(c, 0);
}

void offline_construct(X86 *c) {
    log_once("netcomengine3", "NetComEngine3: this build has no network; every login fails");
    set_eax(c, c->r[R_ECX]);
}

void offline_login(X86 *c) {
    set_eax(c, 1);
}

void offline_empty_string(X86 *c) {
    static const uint32_t empty = heap_alloc(4, true);
    set_eax(c, empty);
}

void offline_counters(X86 *c) {
    const uint32_t result = arg(c, 0);
    for (uint32_t offset = 0; offset < 20; offset += 4)
        wr32(result + offset, 0);
    set_eax(c, result);
}

const ImportShim g_shims[] = {
    {"NetComEngine3.dll", "?GetStationID@CNetComEngine3@netcom3@rd@@UBEHXZ", 0, offline_zero},
    {"NetComEngine3.dll", "?GetNetComMessagesCount@CNetComEngine3@netcom3@rd@@QBEHXZ", 0,
     offline_zero},
    {"NetComEngine3.dll", "?GetNextGameLobbyCommandSize@CNetComEngine3@netcom3@rd@@QBEIXZ", 0,
     offline_zero},
    {"NetComEngine3.dll", "?GetNetComMessage@CNetComEngine3@netcom3@rd@@QBEPBHH@Z", 1,
     offline_zero},
    {"NetComEngine3.dll", "?DropNextGameLobbyCommand@CNetComEngine3@netcom3@rd@@QAEXXZ", 0,
     offline_zero},
    {"NetComEngine3.dll",
     "?GetNextNotification@CNetComEngine3@netcom3@rd@@QAE_NAAW4NetworkNotification@123@AAH@Z", 2,
     offline_zero},
    {"NetComEngine3.dll", "?GetSpeedIndicator@CNetComEngine3@netcom3@rd@@QBEHXZ", 0, offline_zero},
    {"NetComEngine3.dll", "?UpdatePlayersList@CNetComEngine3@netcom3@rd@@QAEXXZ", 0, offline_zero},
    {"NetComEngine3.dll", "?GetPlayersCount@CNetComEngine3@netcom3@rd@@QBEHXZ", 0, offline_zero},
    {"NetComEngine3.dll", "?StartSimulation@CNetComEngine3@netcom3@rd@@QAE_NHHH@Z", 3,
     offline_zero},
    {"NetComEngine3.dll", "?IsHost@CNetComEngine3@netcom3@rd@@QBE_NXZ", 0, offline_zero},
    {"NetComEngine3.dll", "?KickPlayer@CNetComEngine3@netcom3@rd@@QAEXHH@Z", 2, offline_zero},
    {"NetComEngine3.dll", "?GetPlayersNetComID@CNetComEngine3@netcom3@rd@@QBEHH@Z", 1,
     offline_zero},
    {"NetComEngine3.dll", "?IsKicked@CNetComEngine3@netcom3@rd@@QBE_NXZ", 0, offline_zero},
    {"NetComEngine3.dll", "?GetPlayerName@CNetComEngine3@netcom3@rd@@QBEPBGH@Z", 1,
     offline_empty_string},
    {"NetComEngine3.dll", "?GetKickReason@CNetComEngine3@netcom3@rd@@QBEHXZ", 0, offline_zero},
    {"NetComEngine3.dll", "?LeaveGame@CNetComEngine3@netcom3@rd@@QAEXXZ", 0, offline_zero},
    {"NetComEngine3.dll", "?ForceKickPlayer@CNetComEngine3@netcom3@rd@@QAEXH@Z", 1, offline_zero},
    {"NetComEngine3.dll", "?AddNetComMessage@CNetComEngine3@netcom3@rd@@QAEXPBH@Z", 1,
     offline_zero},
    {"NetComEngine3.dll", "?sendFile@CNetComEngine3@netcom3@rd@@QAE_NPBGH@Z", 2, offline_zero},
    {"NetComEngine3.dll", "?GetSteppedCount@CNetComEngine3@netcom3@rd@@QBEHXZ", 0, offline_zero},
    {"NetComEngine3.dll", "?cancelTransfer@CNetComEngine3@netcom3@rd@@QAEXXZ", 0, offline_zero},
    {"NetComEngine3.dll", "?GetInputDelay@CNetComEngine3@netcom3@rd@@QBEHXZ", 0, offline_zero},
    {"NetComEngine3.dll", "?GetFileTransferProgressInPercent@CNetComEngine3@netcom3@rd@@QAEHH@Z", 1,
     offline_zero},
    {"NetComEngine3.dll", "?GetInputBandwidth@NetCom3Test@@QAEHXZ", 0, offline_zero},
    {"NetComEngine3.dll", "?GetInputJitter@NetCom3Test@@QAEHXZ", 0, offline_zero},
    {"NetComEngine3.dll", "?GetInputLatency@NetCom3Test@@QAEHXZ", 0, offline_zero},
    {"NetComEngine3.dll", "?GetInputPacketDropProbability@NetCom3Test@@QAEHXZ", 0, offline_zero},
    {"NetComEngine3.dll", "?GetOutputBandwidth@NetCom3Test@@QAEHXZ", 0, offline_zero},
    {"NetComEngine3.dll", "?GetOutputJitter@NetCom3Test@@QAEHXZ", 0, offline_zero},
    {"NetComEngine3.dll", "?GetOutputLatency@NetCom3Test@@QAEHXZ", 0, offline_zero},
    {"NetComEngine3.dll", "?GetOutputPacketDropProbability@NetCom3Test@@QAEHXZ", 0, offline_zero},
    {"NetComEngine3.dll", "?UpdateSessionsList@CNetComEngine3@netcom3@rd@@QAEXXZ", 0, offline_zero},
    {"NetComEngine3.dll", "??1CNetComEngine3@netcom3@rd@@QAE@XZ", 0, offline_zero},
    {"NetComEngine3.dll",
     "?GetUpdateSessionsListState@CNetComEngine3@netcom3@rd@@QBE?AW4ContextState@123@XZ", 0,
     offline_zero},
    {"NetComEngine3.dll", "?ResetUpdateSessionsListState@CNetComEngine3@netcom3@rd@@QAEXXZ", 0,
     offline_zero},
    {"NetComEngine3.dll", "?GetSessionsCount@CNetComEngine3@netcom3@rd@@QBEHXZ", 0, offline_zero},
    {"NetComEngine3.dll", "?GetSessionName@CNetComEngine3@netcom3@rd@@QBEPBGH@Z", 1,
     offline_empty_string},
    {"NetComEngine3.dll", "?GetSessionDescriptionAttribute@CNetComEngine3@netcom3@rd@@QBEPBGHPBG@Z",
     2, offline_empty_string},
    {"NetComEngine3.dll", "?SetSessionDescriptionAttribute@CNetComEngine3@netcom3@rd@@QAEXPBG0@Z",
     2, offline_zero},
    {"NetComEngine3.dll", "?GetInternetConnectionErrorCode@CNetComEngine3@netcom3@rd@@QBEHXZ", 0,
     offline_zero},
    {"NetComEngine3.dll", "?GetUsername@CNetComEngine3@netcom3@rd@@QBEPBGXZ", 0,
     offline_empty_string},
    {"NetComEngine3.dll", "?ConnectToInternetChat@CNetComEngine3@netcom3@rd@@QAE_NPBG@Z", 1,
     offline_zero},
    {"NetComEngine3.dll", "?IsConnectedToInternetChat@CNetComEngine3@netcom3@rd@@QBE_NXZ", 0,
     offline_zero},
    {"NetComEngine3.dll", "?LeaveInternetChat@CNetComEngine3@netcom3@rd@@QAEXXZ", 0, offline_zero},
    {"NetComEngine3.dll", "?UpdateInternetChatParticipantList@CNetComEngine3@netcom3@rd@@QAEXXZ", 0,
     offline_zero},
    {"NetComEngine3.dll",
     "?GetUpdateInternetChatParticipantListState@CNetComEngine3@netcom3@rd@@QBE?AW4ContextState@"
     "123@XZ",
     0, offline_zero},
    {"NetComEngine3.dll",
     "?ResetUpdateInternetChatParticipantListState@CNetComEngine3@netcom3@rd@@QAEXXZ", 0,
     offline_zero},
    {"NetComEngine3.dll", "?GetInternetChatParticipantsCount@CNetComEngine3@netcom3@rd@@QBEHXZ", 0,
     offline_zero},
    {"NetComEngine3.dll", "?GetInternetChatParticipant@CNetComEngine3@netcom3@rd@@QBEPBGH@Z", 1,
     offline_empty_string},
    {"NetComEngine3.dll", "?IsInternetChatMessageAvailable@CNetComEngine3@netcom3@rd@@QBE_NXZ", 0,
     offline_zero},
    {"NetComEngine3.dll", "?GetNextInternetChatMessageSender@CNetComEngine3@netcom3@rd@@QBEPBGXZ",
     0, offline_empty_string},
    {"NetComEngine3.dll",
     "?GetNextInternetChatMessageSenderAccountName@CNetComEngine3@netcom3@rd@@QBEPBGXZ", 0,
     offline_empty_string},
    {"NetComEngine3.dll", "?GetNextInternetChatMessageText@CNetComEngine3@netcom3@rd@@QBEPBGXZ", 0,
     offline_empty_string},
    {"NetComEngine3.dll", "?PopNextInternetChatMessage@CNetComEngine3@netcom3@rd@@QAEXXZ", 0,
     offline_zero},
    {"NetComEngine3.dll", "?SendInternetChatMessage@CNetComEngine3@netcom3@rd@@QAEXPBG@Z", 1,
     offline_zero},
    {"NetComEngine3.dll", "?GetPlayerGameLobbyData@CNetComEngine3@netcom3@rd@@QBEPBXH@Z", 1,
     offline_zero},
    {"NetComEngine3.dll", "?GetPlayerGameLobbyDataSize@CNetComEngine3@netcom3@rd@@QBEIH@Z", 1,
     offline_zero},
    {"NetComEngine3.dll", "?SetPlayerGameLobbyData@CNetComEngine3@netcom3@rd@@QAEXPBXI@Z", 2,
     offline_zero},
    {"NetComEngine3.dll", "?UpdateGameSettings@CNetComEngine3@netcom3@rd@@QAE_NXZ", 0,
     offline_zero},
    {"NetComEngine3.dll", "?GetGameSettingsSize@CNetComEngine3@netcom3@rd@@QBEIXZ", 0,
     offline_zero},
    {"NetComEngine3.dll", "??1NetCom3Test@@QAE@XZ", 0, offline_zero},
    {"NetComEngine3.dll", "?GetGameSettings@CNetComEngine3@netcom3@rd@@QBEPBXXZ", 0, offline_zero},
    {"NetComEngine3.dll", "?JoinSession@CNetComEngine3@netcom3@rd@@QAE_NPBG0@Z", 2, offline_zero},
    {"NetComEngine3.dll", "?SetGameSettings@CNetComEngine3@netcom3@rd@@QAEXPBXI@Z", 2,
     offline_zero},
    {"NetComEngine3.dll",
     "?SetCheckTransferFileInterface@CNetComEngine3@netcom3@rd@@QAEXPAVCheckTransferFileInterface@"
     "23@@Z",
     1, offline_zero},
    {"NetComEngine3.dll", "?IsSessionCreatorPresent@CNetComEngine3@netcom3@rd@@QBE_NXZ", 0,
     offline_zero},
    {"NetComEngine3.dll", "?IsConnected@CNetComEngine3@netcom3@rd@@QBE_NH@Z", 1, offline_zero},
    {"NetComEngine3.dll", "?CreateSession@CNetComEngine3@netcom3@rd@@QAE_NPBG0@Z", 2, offline_zero},
    {"NetComEngine3.dll", "?SetClientInfo@CNetComEngine3@netcom3@rd@@QAEXPAXI@Z", 2, offline_zero},
    {"NetComEngine3.dll", "?SetDownloadFolder@CNetComEngine3@netcom3@rd@@QAEXPBG@Z", 1,
     offline_zero},
    {"NetComEngine3.dll", "?GetClientInfo@CNetComEngine3@netcom3@rd@@QAE_NHPAXI@Z", 3,
     offline_zero},
    {"NetComEngine3.dll", "?JoinSession@CNetComEngine3@netcom3@rd@@QAE?AW4JoinResult@123@HPBG@Z", 2,
     offline_zero},
    {"NetComEngine3.dll", "?GetJoinSessionErrorCode@CNetComEngine3@netcom3@rd@@QBEHXZ", 0,
     offline_zero},
    {"NetComEngine3.dll", "??0CNetComEngine3@netcom3@rd@@QAE@PBG@Z", 1, offline_construct},
    {"NetComEngine3.dll",
     "?ConnectToInternetLobby@CNetComEngine3@netcom3@rd@@QAE?AW4InternetLoginResult@123@PBG00@Z", 3,
     offline_login},
    {"NetComEngine3.dll",
     "?GetPerformanceCounters@CNetComEngine3@netcom3@rd@@QAE?AUNETCOM3PERFCOUNT@123@XZ", 1,
     offline_counters},
    {"NetComEngine3.dll", "??0NetCom3Test@@QAE@XZ", 0, offline_construct},
    {"NetComEngine3.dll", "?AddChatLine@CNetComEngine3@netcom3@rd@@QAEXHHPBG@Z", 3, offline_zero},
    {"NetComEngine3.dll", "?BeforeGameTick@CNetComEngine3@netcom3@rd@@QAEXXZ", 0, offline_zero},
    {"NetComEngine3.dll", "?GetNextChatLine@CNetComEngine3@netcom3@rd@@QAE_NAAH0PAGH@Z", 4,
     offline_zero},
    {"NetComEngine3.dll", "?TryGameTick@CNetComEngine3@netcom3@rd@@QAE?AW4GameTickResult@123@XZ", 0,
     offline_zero},
    {"NetComEngine3.dll", "?ExecuteGameLobbyCommand@CNetComEngine3@netcom3@rd@@QAEXPBXI@Z", 2,
     offline_zero},
    {"NetComEngine3.dll", "?GetNextGameLobbyCommand@CNetComEngine3@netcom3@rd@@QBEPBXXZ", 0,
     offline_zero},
};

} // namespace

void netcomengine3_register() {
    static bool done = false;
    if (done)
        return;
    done = true;
    imports_register(g_shims, std::size(g_shims));
}
