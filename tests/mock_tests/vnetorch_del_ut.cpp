#define private public
#include "directory.h"
#undef private
#define protected public
#include "orch.h"
#undef protected
#include "ut_helper.h"
#include "mock_orchagent_main.h"
#include "mock_orch_test.h"

namespace vnetorch_del_test
{
    using namespace std;
    using namespace mock_orch_test;

    class VNetOrchDelTest : public MockOrchTest
    {
    protected:
        void ApplyInitialConfigs() override
        {
            Table port_table(m_app_db.get(), APP_PORT_TABLE_NAME);
            auto ports = ut_helper::getInitialSaiPorts();
            for (const auto &it : ports)
            {
                port_table.set(it.first, it.second);
            }
            port_table.set("PortConfigDone", {{"count", to_string(ports.size())}});
            port_table.set("PortInitDone", {{}});
            gPortsOrch->addExistingData(&port_table);
            static_cast<Orch *>(gPortsOrch)->doTask();
        }

        void setVnet(const string &name, const string &tunnel, const string &vni)
        {
            Table tunnelTable(m_app_db.get(), APP_VXLAN_TUNNEL_TABLE_NAME);
            tunnelTable.set(tunnel, {{"src_ip", "10.1.0.32"}});
            m_VxlanTunnelOrch->addExistingData(&tunnelTable);
            static_cast<Orch *>(m_VxlanTunnelOrch)->doTask();

            Table vnetTable(m_app_db.get(), APP_VNET_TABLE_NAME);
            vnetTable.set(name, {{"vxlan_tunnel", tunnel}, {"vni", vni}, {"peer_list", ""}});
            m_vnetOrch->addExistingData(&vnetTable);
            static_cast<Orch *>(m_vnetOrch)->doTask();
        }

        void delVnet(const string &name)
        {
            auto consumer = dynamic_cast<Consumer *>(m_vnetOrch->getExecutor(APP_VNET_TABLE_NAME));
            consumer->addToSync({{name, DEL_COMMAND, {}}});
            static_cast<Orch *>(m_vnetOrch)->doTask(*consumer);
        }

        // An empty ipPrefix binds without an IPv4 address, as an
        // ipv6_use_link_local_only interface does.
        void bindIntf(const string &port, const string &vnet, const string &ipPrefix)
        {
            Table intfTable(m_app_db.get(), APP_INTF_TABLE_NAME);
            intfTable.set(port, {{"vnet_name", vnet}});
            if (!ipPrefix.empty())
            {
                intfTable.set(port + ":" + ipPrefix, {{"scope", "global"}, {"family", "IPv4"}});
            }
            gIntfsOrch->addExistingData(&intfTable);
            static_cast<Orch *>(gIntfsOrch)->doTask();
        }

        // Unbind the way intfmgrd does: the IP DEL and the interface DEL are
        // separate INTF_TABLE deletes. IntfsOrch keeps the interface DEL pending
        // until the IP is gone, so drain twice.
        void unbindIntf(const string &port, const string &ipPrefix)
        {
            auto consumer = dynamic_cast<Consumer *>(gIntfsOrch->getExecutor(APP_INTF_TABLE_NAME));
            if (!ipPrefix.empty())
            {
                consumer->addToSync({{port + ":" + ipPrefix, DEL_COMMAND, {}}});
            }
            consumer->addToSync({{port, DEL_COMMAND, {}}});
            static_cast<Orch *>(gIntfsOrch)->doTask(*consumer);
            static_cast<Orch *>(gIntfsOrch)->doTask(*consumer);
        }

        sai_object_id_t rifOf(const string &port)
        {
            Port p;
            if (!gPortsOrch->getPort(port, p))
            {
                return SAI_NULL_OBJECT_ID;
            }
            return p.m_rif_id;
        }

        // cfgmgr can deliver the VNET delete before the delete of an interface
        // bound to it. The VNET must wait until the interface is gone: removing
        // it first fails the VR removal (the RIF still references the VR) and
        // leaves the interface delete waiting for a VNET that no longer exists.
        void checkVnetDeleteWaitsForBoundInterface(const string &ipPrefix)
        {
            setVnet("Vnet1", "tunnel_v4", "10001");
            ASSERT_TRUE(m_vnetOrch->isVnetExists("Vnet1"));

            bindIntf("Ethernet20", "Vnet1", ipPrefix);
            ASSERT_NE(rifOf("Ethernet20"), SAI_NULL_OBJECT_ID);

            // The VNET delete arrives first: it is deferred, not torn down.
            delVnet("Vnet1");
            EXPECT_TRUE(m_vnetOrch->isVnetExists("Vnet1"));

            // The interface delete still finds its VNET and removes the RIF.
            unbindIntf("Ethernet20", ipPrefix);
            EXPECT_EQ(rifOf("Ethernet20"), SAI_NULL_OBJECT_ID);

            // The pending VNET delete is retried and now completes.
            static_cast<Orch *>(m_vnetOrch)->doTask();
            EXPECT_FALSE(m_vnetOrch->isVnetExists("Vnet1"));
        }
    };

    // Numbered interface: the IP DEL clears IntfsOrch's VNET binding, so the
    // interface DEL removes the RIF without going through VNetOrch.
    TEST_F(VNetOrchDelTest, VnetDeleteWaitsForBoundInterface)
    {
        checkVnetDeleteWaitsForBoundInterface("10.10.0.8/31");
    }

    // Unnumbered (ipv6_use_link_local_only) interface: the interface DEL goes
    // through VNetOrch::delIntf() and needs the VNET to still exist.
    TEST_F(VNetOrchDelTest, VnetDeleteWaitsForBoundUnnumberedInterface)
    {
        checkVnetDeleteWaitsForBoundInterface("");
    }
}
