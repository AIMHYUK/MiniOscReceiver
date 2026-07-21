using UnrealBuildTool;

public class MiniOscReceiver : ModuleRules
{
	public MiniOscReceiver(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		// 이 프로젝트의 핵심: 언리얼 OSC 플러그인("OSC" 모듈)에 의존하지 않는다.
		// Sockets  - FSocket, ISocketSubsystem 등 저수준 소켓 API
		// Networking - FUdpSocketBuilder, FUdpSocketReceiver 등 빌더/수신 헬퍼
		PublicDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"InputCore",
			"Sockets",
			"Networking"
		});
	}
}
