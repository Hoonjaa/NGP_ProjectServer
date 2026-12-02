#include <cmath>
#include "PacketIO.h"
#include "Header/Protocol.h"
#include "Collision.h"
#include "SpawnPoints.h"



void C2S_RecvLoginInfo(PacketJob job) 
{
	if (job.packet.size() != sizeof(C2S_Login)) return;

	C2S_Login login{};
	std::memcpy(&login, job.packet.data(), sizeof(login));
	if (login.size != sizeof(login) || login.type != C2S_LOGIN) return;

	EnterCriticalSection(&cs);
	auto targets = clients;
	LeaveCriticalSection(&cs);

	std::shared_ptr<ClientSession> source;
	std::array<bool, 3> usedIDs{};
	for (const auto& target : targets) {
		if (!target) continue;
		if (target->socket == job.client_sock) source = target;
		const short id = target->player.PlayerID;
		if (id >= 0 && static_cast<std::size_t>(id) < usedIDs.size())
			usedIDs[id] = true;
	}

	if (!source || source->player.PlayerID >= 0) return;
	short playerID = -1;
	for (std::size_t i = 0; i < usedIDs.size(); ++i) {
		if (!usedIDs[i]) {
			playerID = static_cast<short>(i);
			break;
		}
	}
	if (playerID < 0) return;

	SpawnPoint spawn{};
	if (!TrySelectSpawnPoint(targets, spawn)) return;

	source->player.SetPosition(spawn.x, spawn.z);
	std::memcpy(source->player.name, login.name, sizeof(source->player.name));
	source->player.name[sizeof(source->player.name) - 1] = '\0';

	const auto queuePacket = [](ClientSession& target, const auto& packet) {
		std::vector<unsigned char> bytes(sizeof(packet));
		std::memcpy(bytes.data(), &packet, sizeof(packet));
		return target.outgoing.job_push(bytes);
	};

	S2C_LoginResult result{}; // 로그인 결과를 새로 로그인한 클라이언트에게 전송
	result.size = static_cast<unsigned char>(sizeof(result));
	result.type = S2C_LOGINRESULT;
	result.player_id = playerID;
	result.x = spawn.x;
	result.z = spawn.z;
	if (!queuePacket(*source, result)) return;
	source->player.PlayerID = playerID;

	S2C_OtherLogin newcomer{}; // 새로운 플레이어 정보를 다른 클라이언트에게 전송
	newcomer.size = static_cast<unsigned char>(sizeof(newcomer));
	newcomer.type = S2C_OTHERLOGIN;
	newcomer.player_id = playerID;
	newcomer.x = spawn.x;
	newcomer.z = spawn.z;
	std::memcpy(newcomer.name, source->player.name, sizeof(newcomer.name));

	for (const auto& target : targets) {
		if (!target || target == source || target->player.PlayerID < 0) continue;
		queuePacket(*target, newcomer);

		S2C_OtherLogin existing{}; // 기존 플레이어 정보를 새로 로그인한 클라이언트에게 전송
		existing.size = static_cast<unsigned char>(sizeof(existing));
		existing.type = S2C_OTHERLOGIN;
		existing.player_id = target->player.PlayerID;
		existing.x = target->player.Pos_x;
		existing.z = target->player.Pos_z;
		std::memcpy(existing.name, target->player.name, sizeof(existing.name));
		queuePacket(*source, existing);
	}
}
// 민제
void C2S_RecvMoveInfo(PacketJob job) 
{
	if (job.packet.size() != sizeof(C2S_MoveInfo)) return;
	C2S_MoveInfo response{};
	std::memcpy(&response, job.packet.data(), sizeof(response));

	EnterCriticalSection(&cs);
	auto targets = clients;
	LeaveCriticalSection(&cs);
	for (const auto& source : targets) {
		if (!source || source->socket != job.client_sock) continue;
		
		source->player.w = response.w;
		source->player.a = response.a;
		source->player.s = response.s;
		source->player.d = response.d;
	}
}

// 재훈
void C2S_RecvShootInfo(PacketJob job) 
{
	if (job.packet.size() != sizeof(C2S_ShootInfo)) return;
	C2S_ShootInfo response{};
	std::memcpy(&response, job.packet.data(), sizeof(response));

	EnterCriticalSection(&cs);
	auto targets = clients;
	LeaveCriticalSection(&cs);

	float3 pos = { response.x, response.y, response.z };
	float3 dir = { response.dx, response.dy, response.dz };
	for (const auto& source : targets) {
		if (!source || source->socket != job.client_sock || source->player.PlayerID < 0) {
			continue;
		}

		source->player.AddBullet(pos, dir);
		S2C_SendOtherShootInfo(source->player.PlayerID, pos);
		return;
	}
}

// 민제
void C2S_RecvChatInfo(PacketJob job)
{
	if (job.packet.size() != sizeof(C2S_ChatInfo)) return;
	C2S_ChatInfo chat{};

	std::memcpy(&chat, job.packet.data(), sizeof(chat));// 패킷 데이터를 chat 구조체에 복사
	// 이렇게 하는 이유는 패킷을 구조체로 변환하여 사용하면 코드가 더 직관적이고 유지보수가 쉬워지기 때문임.


	printf(
		"Received chat from player %d: %.*s\n",
		chat.player_id,
		MAX_CHAT_MSG_LEN,
		chat.msg
	);

	S2C_Chat response{};
	response.size = sizeof(response);
	response.type = S2C_CHAT;
	response.player_id = chat.player_id;
	std::memcpy(response.msg, chat.msg, sizeof(chat.msg));

	const unsigned char* begin = reinterpret_cast<const unsigned char*>(&response);

	std::vector<unsigned char> responsePacket(begin, begin + sizeof(response));

	std::array<std::shared_ptr<ClientSession>, 3> targets{};

	EnterCriticalSection(&cs);
	targets = clients;
	LeaveCriticalSection(&cs);

	for (const auto& target : targets) {
		if (target && target->player.PlayerID >= 0 && target->socket != job.client_sock) {
			target->outgoing.job_push(responsePacket);
		}
	}
}

// 민제
void C2S_RecvForwardInfo(PacketJob job) 
{
	if (job.packet.size() != sizeof(C2S_ForwardInfo)) return;
	C2S_ForwardInfo response{};
	std::memcpy(&response, job.packet.data(), sizeof(response));

	EnterCriticalSection(&cs);
	auto targets = clients;
	LeaveCriticalSection(&cs);
	for (const auto& source : targets) { 
		if (!source || source->socket != job.client_sock) continue;
		source->player.pitch = response.pitch;
		source->player.yaw = response.yaw;
	}
	S2C_SendOtherForwardInfo();
}

// 민제
void C2S_RecvReloadingInfo(PacketJob job)
{
	if (job.packet.size() != sizeof(C2S_Reloading)) return;

	EnterCriticalSection(&cs);
	const auto targets = clients;
	LeaveCriticalSection(&cs);

	short playerId = -1;
	for (const auto& source : targets) {
		if (source && source->socket == job.client_sock && source->player.isalive) {
			playerId = source->player.PlayerID;
			break;
		}
	}
	if (playerId < 0) return;

	S2C_OtherReloading response{};
	response.size = static_cast<unsigned char>(sizeof(response));
	response.type = S2C_OTHERRELOADING;
	response.player_id = playerId;
	std::vector<unsigned char> bytes(sizeof(response));
	std::memcpy(bytes.data(), &response, sizeof(response));

	for (const auto& target : targets) {
		if (target && target->player.PlayerID >= 0 && target->player.PlayerID != playerId)
			target->outgoing.job_push(bytes);
	}
}

void S2C_SendPlayerMoveInfo(short player_id, float x, float z)
{
	EnterCriticalSection(&cs);
	auto targets = clients;
	LeaveCriticalSection(&cs);

	S2C_OtherMove response{};
	response.size = sizeof(response);
	response.type = S2C_OTHERMOVE;
	response.player_id = static_cast<short>(player_id);
	response.x = x;
	response.z = z;

	std::vector<unsigned char> responsepacket(sizeof(response));
	std::memcpy(responsepacket.data(), &response, sizeof(response));

	for (const auto& target : targets) {
		if (target && target->player.PlayerID >= 0 && target->player.PlayerID == player_id) {
			target->outgoing.job_push(responsepacket);
		}
	}
}

void S2C_SendOtherMoveInfo(short player_id)
{
	EnterCriticalSection(&cs);
	auto targets = clients;
	LeaveCriticalSection(&cs);
	float x = 0.0f, z = 0.0f;

	for (const auto& target : targets) {
		if (!target || target->player.PlayerID < 0 || target->player.PlayerID != player_id) continue;
		x = target->player.Pos_x;
		z = target->player.Pos_z;
	}

	S2C_OtherMove response{};
	response.size = sizeof(response);
	response.type = S2C_OTHERMOVE;
	response.player_id = static_cast<short>(player_id);
	response.x = x;
	response.z = z;

	std::vector<unsigned char> responsepacket(sizeof(response));
	std::memcpy(responsepacket.data(), &response, sizeof(response));

	for (const auto& target : targets) {
		if (target && target->player.PlayerID >= 0 && target->player.PlayerID != player_id) {
			target->outgoing.job_push(responsepacket);
		}
	}	
}

void S2C_SendPlayerHPInfo(short player_id, int HP)
{
	EnterCriticalSection(&cs);
	auto targets = clients;
	LeaveCriticalSection(&cs);
	S2C_HitInfo response{};
	response.size = sizeof(response);
	response.type = S2C_HITINFO;
	response.player_id = player_id;
	response.HP = HP;
	std::vector<unsigned char> responsepacket(sizeof(response));
	std::memcpy(responsepacket.data(), &response, sizeof(response));
	for (const auto& target : targets) {
		if (target && target->player.PlayerID >= 0) {
			target->outgoing.job_push(responsepacket);
		}
	}
	
}

void S2C_SendDeathInfo(short player_id, short killer_id)
{
	EnterCriticalSection(&cs);
	auto targets = clients;
	LeaveCriticalSection(&cs);
	S2C_Death response{};
	response.size = sizeof(response);
	response.type = S2C_DEATH;
	response.player_id = player_id;
	response.killer_id = killer_id;
	std::vector<unsigned char> responsepacket(sizeof(response));
	std::memcpy(responsepacket.data(), &response, sizeof(response));
	for (const auto& target : targets) {
		if (target && target->player.PlayerID >= 0) {
			target->outgoing.job_push(responsepacket);
		}
	}
	
}

void S2C_SendRespawnInfo(short player_id, float x, float y)
{
	EnterCriticalSection(&cs);
	auto targets = clients;
	LeaveCriticalSection(&cs);
	S2C_Respawn response{};
	response.size = sizeof(response);
	response.type = S2C_REASPAWN;
	response.player_id = player_id;
	response.x = x;
	response.z = y;
	std::vector<unsigned char> responsepacket(sizeof(response));
	std::memcpy(responsepacket.data(), &response, sizeof(response));
	for (const auto& target : targets) {
		if (target && target->player.PlayerID >= 0) {
			target->outgoing.job_push(responsepacket);
		}
	}
	
}

void S2C_SendReleaseInvincibilityInfo(short player_id)
{
	EnterCriticalSection(&cs);
	auto targets = clients;
	LeaveCriticalSection(&cs);
	S2C_ReleaseInvincibility response{};
	response.size = sizeof(response);
	response.type = S2C_RELEASEINVINCIBILITY;
	response.player_id = player_id;
	std::vector<unsigned char> responsepacket(sizeof(response));
	std::memcpy(responsepacket.data(), &response, sizeof(response));
	for (const auto& target : targets) {
		if (target && target->player.PlayerID >= 0) {
			target->outgoing.job_push(responsepacket);
		}
	}
	
}

void S2C_SendOtherForwardInfo()
{
	EnterCriticalSection(&cs);
	auto targets = clients;
	LeaveCriticalSection(&cs);

	for (const auto& source : targets) {
		if (!source || source->player.PlayerID < 0) continue;
		const auto& player = source->player;
		S2C_OtherForward response{};
		response.size = sizeof(response);
		response.type = S2C_OTHERFORWARD;
		response.player_id = static_cast<short>(player.PlayerID);
		response.pitch = player.pitch;
		response.yaw = player.yaw;
		std::vector<unsigned char> responsepacket(sizeof(response));
		std::memcpy(responsepacket.data(), &response, sizeof(response));
		for (const auto& target : targets) {
			if (target && target->player.PlayerID >= 0 && target != source) {
				target->outgoing.job_push(responsepacket);
			}
		}
	}
}

void S2C_SendOtherShootInfo(short player_id, float3 pos)
{
	EnterCriticalSection(&cs);
	const auto targets = clients;
	LeaveCriticalSection(&cs);

	S2C_OtherShootInfo response{};
	response.size = static_cast<unsigned char>(sizeof(response));
	response.type = S2C_OTHERSHOOTINFO;
	response.player_id = player_id;
	response.x = pos.x;
	response.y = pos.y;
	response.z = pos.z;

	std::vector<unsigned char> bytes(sizeof(response));
	std::memcpy(bytes.data(), &response, sizeof(response));

	for (const auto& target : targets) {
		if (target && target->player.PlayerID >= 0 && target->player.PlayerID != player_id) {
			target->outgoing.job_push(bytes);
		}
	}
}

void S2C_SendBulletMoveInfo(short player_id, unsigned int index, float3 pos)
{
	EnterCriticalSection(&cs);
	const auto targets = clients;
	LeaveCriticalSection(&cs);

	S2C_BulletMove response{};
	response.size = static_cast<unsigned char>(sizeof(response));
	response.type = S2C_BULLETMOVE;
	response.player_id = player_id;
	response.index = index;
	response.x = pos.x;
	response.y = pos.y;
	response.z = pos.z;

	std::vector<unsigned char> responsePacket(sizeof(response));
	std::memcpy(responsePacket.data(), &response, sizeof(response));

	for (const auto& target : targets) {
		if (target && target->player.PlayerID >= 0) {
			target->outgoing.job_push(responsePacket);
		}
	}
}

void S2C_SendBulletDeleteInfo(short player_id, unsigned int index)
{
	EnterCriticalSection(&cs);
	const auto targets = clients;
	LeaveCriticalSection(&cs);

	S2C_BulletDelete response{};
	response.size = static_cast<unsigned char>(sizeof(response));
	response.type = S2C_BULLETDELETE;
	response.player_id = player_id;
	response.index = index;

	std::vector<unsigned char> responsePacket(sizeof(response));
	std::memcpy(responsePacket.data(), &response, sizeof(response));

	for (const auto& target : targets) {
		if (target && target->player.PlayerID >= 0) {
			target->outgoing.job_push(responsePacket);
		}
	}
}

void S2C_SendGameStateInfo(unsigned char state)
{
	EnterCriticalSection(&cs);
	const auto targets = clients;
	LeaveCriticalSection(&cs);

	S2C_GameState packet{};
	packet.size = static_cast<unsigned char>(sizeof(packet));
	packet.type = S2C_GAMESTATE;
	packet.state = static_cast<unsigned char>(state);

	std::vector<unsigned char> bytes(sizeof(packet));
	std::memcpy(bytes.data(), &packet, sizeof(packet));

	for (const auto& target : targets) {
		if (target && target->player.PlayerID >= 0)
			target->outgoing.job_push(bytes);
	}
}

void S2C_SendGameEndInfo(const PlayerInfo& winner)
{
	EnterCriticalSection(&cs);
	const auto targets = clients;
	LeaveCriticalSection(&cs);

	S2C_GameEnd packet{};
	packet.size = static_cast<unsigned char>(sizeof(packet));
	packet.type = S2C_GAMEEND;
	packet.winner_id = winner.PlayerID;
	std::memcpy(packet.winner_name, winner.name, sizeof(packet.winner_name));
	packet.winner_name[sizeof(packet.winner_name) - 1] = '\0';

	std::vector<unsigned char> bytes(sizeof(packet));
	std::memcpy(bytes.data(), &packet, sizeof(packet));

	for (const auto& target : targets) {
		if (target && target->player.PlayerID >= 0)
			target->outgoing.job_push(bytes);
	}
}

void S2C_LogoutClient(SOCKET socket)
{
	std::shared_ptr<ClientSession> disconnected;

	EnterCriticalSection(&cs);
	for (auto& session : clients) {
		if (session && session->socket == socket) {
			disconnected.swap(session);
			break;
		}
	}
	const auto targets = clients;
	LeaveCriticalSection(&cs);

	if (!disconnected) return;
	closesocket(socket);

	for (auto* bullet : disconnected->player.bullets)
		delete bullet;
	disconnected->player.bullets.clear();

	const short playerId = disconnected->player.PlayerID;
	if (playerId < 0) return;

	S2C_OtherLogout packet{};
	packet.size = static_cast<unsigned char>(sizeof(packet));
	packet.type = S2C_OTHERLOGOUT;
	packet.player_id = playerId;
	const auto* begin = reinterpret_cast<const unsigned char*>(&packet);
	const std::vector<unsigned char> bytes(begin, begin + sizeof(packet));

	for (const auto& target : targets) {
		if (target && target->player.PlayerID >= 0)
			target->outgoing.job_push(bytes);
	}
}