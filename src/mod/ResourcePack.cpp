#ifdef LL_PLAT_S
#include "mod/Entry.h"
#include "mod/Global.h"

#include "ll/api/service/Bedrock.h"
#include "mc/resources/Pack.h"
#include "mc/resources/PackInstance.h"
#include "mc/resources/PackSettingsFactory.h"
#include "mc/resources/ResourcePack.h"
#include "mc/resources/ResourcePackManager.h"
#include "mc/resources/ResourcePackRepository.h"
#include "mc/resources/ResourcePackStack.h"
#include "mc/scripting/modules/PackManifest.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/PackInstanceId.h"

namespace terra_reshape {

void Entry::enableResourcePack() {
    auto  level   = ll::service::getLevel();
    auto  repo    = ll::service::getResourcePackRepository();
    auto* manager = level ? level->getClientResourcePackManager() : nullptr;
    if (!manager || !repo) {
        logger.error(tr("resource_pack.unavailable"));
        return;
    }

    // LL 扫描模组资源包目录，BDS 从客户端资源包栈生成进服下载列表。
    auto const id = mce::UUID::fromString("19985408-96a1-42a6-a1ae-23f590a8e98a");
    auto activePack = [&] {
        std::string identity;
        manager->iteratePacks([&](PackInstance const& instance) {
            auto const& packId = instance.mPack->mImpl->mPack->mManifest->mIdentity.get();
            if (packId.mId.get() == id) identity = packId.asString();
        });
        return identity;
    };
    auto active = activePack();
    if (active.empty()) {
        auto candidates = repo->getResourcePacksByUUID(id);
        if (candidates.empty()) {
            logger.error(tr("resource_pack.missing"));
            return;
        }
        auto const& manifest = *candidates.front()->mImpl->mPack->mManifest;
        auto pack = repo->getResourcePackForPackId(manifest.mIdentity);
        if (!pack) {
            logger.error(tr("resource_pack.missing"));
            return;
        }

        // 原地追加资源包，保留世界已有的包及顺序。
        IResourcePackRepository const& source = *repo;
        Bedrock::NotNullNonOwnerPtr<IResourcePackRepository const> repository{source};
        auto& stack = manager->mLevelStack;
        if (!stack) {
            stack = std::make_unique<ResourcePackStack>(std::vector<PackInstanceId>{}, repository, false);
        }
        auto* settings = repo->getPackSettingsFactory().getPackSettings(manifest, {});
        stack->add({pack, -1, false, settings}, repository, false);
        // setStack 会读取原栈，不能把管理器自己的 mLevelStack 移走再传回。
        manager->_composeFullStack();
        active = activePack();
    }
    if (active.empty()) {
        logger.error(tr("resource_pack.unavailable"));
        return;
    }
    logger.info(tr("resource_pack.ready", active));
}

} // namespace terra_reshape
#endif
