#include "Header/WorkerThread.h"
#include "Header/ServerTypes.h"
#include "Header/Protocol.h"
#include "Header/Common.h"
#include "PacketIO.h"
#include "Timer.h"
#include "SpawnPoints.h"
#include "Collision.h"
#include <algorithm>
#include <type_traits>
#include <cstring>
#include <iostream>

namespace {
	enum class GameState {
		Waiting,
		Countdown,
		Playing,
		Finished
	};
	GameState gameState = GameState::Waiting;
	constexpr unsigned char requiredPlayers = 3;
	S2C_GameEnd gameEndPacket{};

	using Sessions = decltype(clients);

	Sessions GetSessions()
	{
		EnterCriticalSection(&cs);
		const auto sessions = clients;
		LeaveCriticalSection(&cs);
		return sessions;
	}

	unsigned char CountRestartVotes(const Sessions& sessions)
	{
		return static_cast<unsigned char>(std::count_if(sessions.begin(), sessions.end(),
			[](const auto& session) {
				return session && session->player.PlayerID >= 0 && session->votedToRestart;
			}));
	}

	void StartGame()
	{
		gameState = GameState::Playing;
		S2C_SendGameStateInfo(static_cast<unsigned char>(gameState));
	}

	void FinishGame(const PlayerInfo& winner)
	{
		if (gameState != GameState::Playing)
			return;

		gameState = GameState::Finished;
		gameEndPacket = { sizeof(S2C_GameEnd), S2C_GAMEEND, winner.PlayerID, {} };
		std::memcpy(gameEndPacket.winner_name, winner.name, sizeof(winner.name));
		S2C_SendGameEndInfo(gameEndPacket);
		S2C_SendRestartVoteInfo(0, requiredPlayers);
	}

	Timer countdownTimer(1.0 / 3.0, StartGame);

	void StartCountdown(const Sessions& sessions)
	{
		constexpr SpawnPoint spawns[] = {
			{-20.0f, -20.0f},
			{ 20.0f, -15.0f},
			{ 10.0f,  20.0f},
		};
		const bool restarting = gameState == GameState::Finished;
		const int offset = rand() % requiredPlayers;

		for (const auto& session : sessions) {
			auto& player = session->player;
			if (restarting) {
				session->votedToRestart = false;
				player.isalive = true;
				player.HP = 200;
				player.Kill = 0;
				player.Death = 0;
				player.AmmoCount = 30;
				player.IsReroeading = false;
				player.Respawn_time = 0;
				player.Mujuck_time = 0;
				player.w = player.a = player.s = player.d = 0;
				for (auto* bullet : player.bullets)
					delete bullet;
				player.bullets.clear();
			}

			const auto& spawn = spawns[(player.PlayerID + offset) % requiredPlayers];
			player.SetPosition(spawn.x, spawn.z);
			S2C_SendPlayerMoveInfo(player.PlayerID, spawn.x, spawn.z);
			S2C_SendOtherMoveInfo(player.PlayerID);
		}

		gameState = GameState::Countdown;
		S2C_SendGameStateInfo(static_cast<unsigned char>(gameState));
		countdownTimer.Reset();
	}

	void ReceiveRestartVote(const PacketJob& job, ClientSession& source)
	{
		if (gameState != GameState::Finished || job.packet.size() != sizeof(C2S_RestartVote)
			|| source.votedToRestart) return;

		source.votedToRestart = true;
		const auto sessions = GetSessions();
		const auto votes = CountRestartVotes(sessions);
		S2C_SendRestartVoteInfo(votes, requiredPlayers);
		if (votes == requiredPlayers)
			StartCountdown(sessions);
	}
}

DWORD WINAPI worker_thread(LPVOID arg)
{
	Timer logicTimer(60, Logic);
	Timer StateCheckTimer(20, CheckGameState);

	JobContainer<PacketJob>* workContainer = static_cast<JobContainer<PacketJob>*>(arg);
	PacketJob job = {};
	while(1) // 우선은 작업 스레드가 컨테이너에서 작업을 꺼내 처리하는 루프만 구현.
	{
		/*
		재훈이가 서버클라 타이머 동기화 타이머 만들면
		워커 루프
			다음 틱까지 남은 시간만큼 패킷을 기다림
			패킷이 들어오면 처리
			사격 패킷이면 서버 월드에 총알을 추가
		틱 시간이 되면
			각 총알의 다음 위치를 계산
			이전 위치에서 다음 위치까지의 경로로 충돌 검사
			피격 결과를 대상 클라이언트의 완료 큐에 넣음
		처럼 구현해야함.
		*/
		logicTimer.Update();
		std::cout << "Logic TPS: " << logicTimer.GetTPS() << std::endl;


		StateCheckTimer.Update();
		if (!workContainer->TryPop(job))
			continue;

		if (job.kind == PacketJob::Kind::Stop)
			break;
		if (job.kind == PacketJob::Kind::Disconnect) {
			S2C_LogoutClient(job.client_sock);
			if (gameState == GameState::Countdown)
				CheckGameState();
			if (gameState == GameState::Finished)
				S2C_SendRestartVoteInfo(CountRestartVotes(GetSessions()), requiredPlayers);
			continue;
		}

		const auto headerSize = sizeof(unsigned char) + sizeof(PACKET_TYPE);
		if (job.packet.size() < headerSize)
			continue;

		std::underlying_type_t<PACKET_TYPE> packetType = 0;
		//underlying_type_t<PACKET_TYPE>은 enum을 저장하는 데 쓰이는 정수 타입을 의미. 먼저 정수로 읽고 패킷타입과 비교

		std::memcpy( 
			&packetType,
			job.packet.data() + sizeof(unsigned char),
			sizeof(packetType)
		);

		if (packetType == C2S_LOGIN) {
			if (gameState == GameState::Waiting) {
				C2S_RecvLoginInfo(job);
			}
			else {
				for (const auto& session : GetSessions()) {
					if (session && session->socket == job.client_sock &&
						session->player.PlayerID < 0) {
						shutdown(session->socket, SD_BOTH);
						break;
					}
				}
			}
			continue;
		}

		const auto sessions = GetSessions();
		const auto source = std::find_if(sessions.begin(), sessions.end(), [&](const auto& session) {
			return session && session->socket == job.client_sock && session->player.PlayerID >= 0;
		});
		if (source == sessions.end()) continue;

		if (gameState == GameState::Finished &&
			(packetType == C2S_MOVEINFO || packetType == C2S_SHOOTINFO ||
				packetType == C2S_FORWARDINFO || packetType == C2S_RELOADING)) {
			continue;
		}
		switch (packetType)
		{
		case C2S_CHATINFO:		C2S_RecvChatInfo(job);			break;
		case C2S_MOVEINFO:		C2S_RecvMoveInfo(job);			break;
		case C2S_SHOOTINFO:		C2S_RecvShootInfo(job);			break;
		case C2S_FORWARDINFO:	C2S_RecvForwardInfo(job);		break;
		case C2S_RELOADING:		C2S_RecvReloadingInfo(job);		break;
		case C2S_RESTARTVOTE:	ReceiveRestartVote(job, **source); break;
		
		default:
			break;
		}
	}
	return 0;
}

void Logic()
{
	if (gameState == GameState::Finished)
		return;

	const auto targets = GetSessions();
	if (gameState == GameState::Playing) {
		for (const auto& source : targets) {
			if (source && source->player.PlayerID >= 0 && source->player.Kill >= 5) {
				FinishGame(source->player);
				return;
			}
		}
	}

	if (gameState != GameState::Countdown) {
		for (const auto& source : targets) {
			if (!source || source->player.PlayerID < 0)
				continue;

			source->player.Update();
			S2C_SendPlayerMoveInfo(source->player.PlayerID, source->player.Pos_x, source->player.Pos_z);
			S2C_SendOtherMoveInfo(source->player.PlayerID);
		}
	}

	if (gameState == GameState::Playing)
		CheckBulletPlayerCollision(targets);
}



void PlayerInfo::Update()
{
	int forwardInput = w - s;
	int rightInput = d - a;

	float forwardX = std::cos(yaw);
	float forwardZ = std::sin(yaw);
	float rightX = -forwardZ;
	float rightZ = forwardX;

	float nextX = Pos_x + moveSpeed * (forwardX * forwardInput + rightX * rightInput);
	float nextZ = Pos_z + moveSpeed * (forwardZ * forwardInput + rightZ * rightInput);

	const bool inBounds =
		nextX >= -25.0f && nextX <= 25.0f &&
		nextZ >= -25.0f && nextZ <= 25.0f;

	if (inBounds && !CheckPlayerObstacleCollision(nextX, nextZ, BB.width * 0.5f)) {
		Pos_x = nextX;
		Pos_z = nextZ;
		BB.center.x = nextX;
		BB.center.z = nextZ;
	}

	if (Mujuck_time > 0) {
		if (Mujuck_time > 1.0f / 60.0f) {
			Mujuck_time -= 1.0f / 60.0f;
		}
		else {
			Mujuck_time = 0;
			S2C_SendReleaseInvincibilityInfo(PlayerID);
		}
	}
	if (!isalive && Respawn_time > 0) {
		if (Respawn_time > 1.0f / 60.0f) {
			Respawn_time -= 1.0f / 60.0f;
		}
		else {
			std::array<SpawnPoint, 5> Points{ {
				{-20.0f, -20.0f},
				{ 20.0f, -15.0f},
				{ 10.0f,  20.0f},
				{-15.0f,  15.0f},
				{  5.0f,   5.0f},
			} };
			Respawn_time = 0;
			Mujuck_time = 3.0f;
			isalive = true;
			HP = 200;
			AmmoCount = 30;
			IsReroeading = false;
			SpawnPoint spawn = Points[rand() % 5];
			SetPosition(spawn.x, spawn.z);
			S2C_SendRespawnInfo(PlayerID, Pos_x, Pos_z);
		}
	}

	for (auto it = bullets.begin(); it != bullets.end(); ) {
		Bullet* bullet = *it;
		bullet->Update();

		const auto index = static_cast<unsigned int>(it - bullets.begin());

		if (bullet->currentTime >= bullet->lifeTime) {
			S2C_SendBulletDeleteInfo(PlayerID, index);
			delete bullet;
			it = bullets.erase(it);
			continue;
		}

		S2C_SendBulletMoveInfo(PlayerID, index, bullet->position);
		++it;
	}
}

void CheckGameState()
{
	const auto sessions = GetSessions();
	const auto loggedInCount = std::count_if(sessions.begin(), sessions.end(), [](const auto& session) {
		return session && session->player.PlayerID >= 0;
	});

	if (loggedInCount <= 1 && gameState != GameState::Waiting) {
		gameState = GameState::Waiting;
		S2C_SendGameStateInfo(static_cast<unsigned char>(gameState));
		return;
	}

	if (gameState == GameState::Playing || gameState == GameState::Finished)
		return;

	if (loggedInCount != requiredPlayers) {
		if (gameState == GameState::Countdown) {
			gameState = GameState::Waiting;
			S2C_SendGameStateInfo(static_cast<unsigned char>(gameState));
		}
		return;
	}

	if (gameState == GameState::Waiting) {
		StartCountdown(sessions);
		return;
	}

	countdownTimer.Update();
}