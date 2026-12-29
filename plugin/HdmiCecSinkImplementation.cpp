/**
* If not stated otherwise in this file or this component's LICENSE
* file the following copyright and licenses apply:
*
* Copyright 2025 RDK Management
*
* Licensed under the Apache License, Version 2.0 (the "License");
* you may not use this file except in compliance with the License.
* You may obtain a copy of the License at
*
* http://www.apache.org/licenses/LICENSE-2.0
*
* Unless required by applicable law or agreed to in writing, software
* distributed under the License is distributed on an "AS IS" BASIS,
* WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
* See the License for the specific language governing permissions and
* limitations under the License.
**/

#include "HdmiCecSinkImplementation.h"

#include "ccec/CCEC.hpp"
#include "ccec/Connection.hpp"
#include "ccec/CECFrame.hpp"
#include "ccec/MessageEncoder.hpp"
#include "UtilsgetRFCConfig.h"

#include "dsDisplay.h"
#include "videoOutputPort.hpp"
#include "manager.hpp"
#include "websocket/URL.h"

#include "UtilsIarm.h"
#include "UtilsJsonRpc.h"
#include "UtilssyncPersistFile.h"
#include "exception.hpp"
#include "hdmiIn.hpp"
#include "dsError.h"

#include <telemetry_busmessage_sender.h>
#include <algorithm>
#include <atomic>

using CCECRequestActiveSource = ::RequestActiveSource;
using CCECSetMenuLanguage = ::SetMenuLanguage;
using CCECRequestShortAudioDescriptor = ::RequestShortAudioDescriptor;

#define TEST_ADD 0
#define HDMICECSINK_REQUEST_MAX_RETRY                 3
#define HDMICECSINK_REQUEST_MAX_WAIT_TIME_MS         2000
#define HDMICECSINK_PING_INTERVAL_MS                 10000
#define HDMICECSINK_WAIT_FOR_HDMI_IN_MS             1000
#define HDMICECSINK_REQUEST_INTERVAL_TIME_MS         500
#define HDMICECSINK_NUMBER_TV_ADDR                     2
#define HDMICECSINK_UPDATE_POWER_STATUS_INTERVA_MS    (60 * 1000)
#define HDMISINK_ARC_START_STOP_MAX_WAIT_MS           4000
#define HDMICECSINK_UPDATE_AUDIO_STATUS_INTERVAL_MS    500


#define SAD_FMT_CODE_AC3 2
#define SAD_FMT_CODE_ENHANCED_AC3 10

#define SYSTEM_AUDIO_MODE_ON 0x01
#define SYSTEM_AUDIO_MODE_OFF 0x00
#define AUDIO_DEVICE_POWERSTATE_OFF 1

#define DEFAULT_VIDEO_LATENCY 100
#define DEFAULT_LATENCY_FLAGS 3
#define DEFAULT_AUDIO_OUTPUT_DELAY 100

//Device Type is TV - Bit 7 is set to 1
#define ALL_DEVICE_TYPES  128

//RC Profile of TV is 3 - Typical TV Remote
#define RC_PROFILE_TV 10

//Device Features supported by TV - ARC Tx
#define DEVICE_FEATURES_TV 4

#define TR181_HDMICECSINK_CEC_VERSION "Device.DeviceInfo.X_RDKCENTRAL-COM_RFC.Feature.HdmiCecSink.CECVersion"


#define CEC_SETTING_ENABLED_FILE "/opt/persistent/ds/cecData_2.json"
#define CEC_SETTING_OTP_ENABLED "cecOTPEnabled"
#define CEC_SETTING_ENABLED "cecEnabled"
#define CEC_SETTING_OSD_NAME "cecOSDName"
#define CEC_SETTING_VENDOR_ID "cecVendorId"

enum {
    DEVICE_POWER_STATE_ON = 0,
    DEVICE_POWER_STATE_OFF = 1
};

static std::vector<uint8_t> defaultVendorId = {0x00,0x19,0xFB};
static VendorID appVendorId = {defaultVendorId.at(0),defaultVendorId.at(1),defaultVendorId.at(2)};
static VendorID lgVendorId = {0x00,0xE0,0x91};
static PhysicalAddress physical_addr = {0x0F,0x0F,0x0F,0x0F};
static LogicalAddress logicalAddress = 0xF;
static OSDName osdName = "TV Box";
static std::atomic<int32_t> powerState{DEVICE_POWER_STATE_OFF};
static std::vector<uint8_t> formatid = {0,0};
static std::vector<uint8_t> audioFormatCode = { SAD_FMT_CODE_ENHANCED_AC3,SAD_FMT_CODE_AC3 };
static uint8_t numberofdescriptor = 2;
static int32_t HdmiArcPortID = -1;
static float cecVersion = 1.4;
static AllDeviceTypes allDevicetype = ALL_DEVICE_TYPES;
static std::vector<RcProfile> rcProfile = {RC_PROFILE_TV};
static std::vector<DeviceFeatures> deviceFeatures = {DEVICE_FEATURES_TV};
static std::atomic<WPEFramework::Exchange::IPowerManager::PowerState> devicePowerState{WPEFramework::Exchange::IPowerManager::POWER_STATE_ON};

#define KEY_UNSUPPORTED 0xFF

#define API_VERSION_NUMBER_MAJOR 1
#define API_VERSION_NUMBER_MINOR 3
#define API_VERSION_NUMBER_PATCH 7

using PowerState = WPEFramework::Exchange::IPowerManager::PowerState;

namespace WPEFramework
{

    namespace Plugin
    {
        SERVICE_REGISTRATION(HdmiCecSinkImplementation, API_VERSION_NUMBER_MAJOR, API_VERSION_NUMBER_MINOR, API_VERSION_NUMBER_PATCH);

        HdmiCecSinkImplementation* HdmiCecSinkImplementation::_instance = nullptr;
        static int libcecInitStatus = 0;

//=========================================== HdmiCecSinkFrameListener =========================================
        void HdmiCecSinkFrameListener::notify(const CECFrame &in) const {
                const uint8_t *buf = NULL;
                char strBuffer[512] = {0}; 
                size_t len = 0;

                in.getBuffer(&buf, &len);
                for (unsigned int i = 0; i < len; i++) {
                   snprintf(strBuffer + (i*3) , sizeof(strBuffer) - (i*3), "%02X ",(uint8_t) *(buf + i));
                }
                LOGINFO("   >>>>>    Received CEC Frame: :%s \n",strBuffer);

                MessageDecoder(processor).decode(in);
       }

//=========================================== HdmiCecSinkProcessor =========================================
       void HdmiCecSinkProcessor::process (const ActiveSource &msg, const Header &header)
       {
             LOGINFO("Command: ActiveSource %s : %s  : %s \n",GetOpName(msg.opCode()),msg.physicalAddress.name().c_str(),msg.physicalAddress.toString().c_str());
         if(!(header.to == LogicalAddress(LogicalAddress::BROADCAST))){
        LOGINFO("Ignore Direct messages, accepts only broadcast messages");
        return;
         }
             HdmiCecSinkImplementation::_instance->addDevice(header.from.toInt());    
             HdmiCecSinkImplementation::_instance->updateActiveSource(header.from.toInt(), msg);
      }
       void HdmiCecSinkProcessor::process (const InActiveSource &msg, const Header &header)
       {
             LOGINFO("Command: InActiveSource %s : %s : %s  \n",GetOpName(msg.opCode()),msg.physicalAddress.name().c_str(),msg.physicalAddress.toString().c_str());
         if(header.to.toInt() == LogicalAddress::BROADCAST){
        LOGINFO("Ignore Broadcast messages, accepts only direct messages");
        return;
         }

             HdmiCecSinkImplementation::_instance->updateInActiveSource(header.from.toInt(), msg);
       }

       void HdmiCecSinkProcessor::process (const ImageViewOn &msg, const Header &header)
       {
             LOGINFO("Command: ImageViewOn from %s\n", header.from.toString().c_str());
         if(header.to.toInt() == LogicalAddress::BROADCAST){
        LOGINFO("Ignore Broadcast messages, accepts only direct messages");
        return;
         }
             HdmiCecSinkImplementation::_instance->addDevice(header.from.toInt());
             HdmiCecSinkImplementation::_instance->updateImageViewOn(header.from.toInt());
       }
       void HdmiCecSinkProcessor::process (const TextViewOn &msg, const Header &header)
       {
             LOGINFO("Command: TextViewOn\n");
         if(header.to.toInt() == LogicalAddress::BROADCAST){
        LOGINFO("Ignore Broadcast messages, accepts only direct messages");
        return;
         }
             HdmiCecSinkImplementation::_instance->addDevice(header.from.toInt());
             HdmiCecSinkImplementation::_instance->updateTextViewOn(header.from.toInt());
       }
       void HdmiCecSinkProcessor::process (const RequestActiveSource &msg, const Header &header)
       {
             LOGINFO("Command: RequestActiveSource\n");
         if(!(header.to == LogicalAddress(LogicalAddress::BROADCAST))){
        LOGINFO("Ignore Direct messages, accepts only broadcast messages");
        return;
         }

             HdmiCecSinkImplementation::_instance->setActiveSource(true);
       }
       void HdmiCecSinkProcessor::process (const Standby &msg, const Header &header)
       {
             LOGINFO("Command: Standby from %s\n", header.from.toString().c_str());
             HdmiCecSinkImplementation::_instance->SendStandbyMsgEvent(header.from.toInt());
       }
       void HdmiCecSinkProcessor::process (const GetCECVersion &msg, const Header &header)
       {
             LOGINFO("Command: GetCECVersion sending CECVersion response \n");
         if(header.to.toInt() == LogicalAddress::BROADCAST){
        LOGINFO("Ignore Broadcast messages, accepts only direct messages");
        return;
         }
             try
             { 
                 if(cecVersion == 2.0) {
             conn.sendToAsync(header.from, MessageEncoder().encode(CECVersion(Version::V_2_0)));
         }
         else{
             conn.sendToAsync(header.from, MessageEncoder().encode(CECVersion(Version::V_1_4)));
         }
         }
             catch(...)
             {
                 LOGWARN("Exception while sending CECVersion ");
             }
       }
       void HdmiCecSinkProcessor::process (const CECVersion &msg, const Header &header)
       {
         bool updateStatus;
             LOGINFO("Command: CECVersion Version : %s \n",msg.version.toString().c_str());

         HdmiCecSinkImplementation::_instance->addDevice(header.from.toInt());
         updateStatus = HdmiCecSinkImplementation::_instance->deviceList[header.from.toInt()].m_isVersionUpdated;
             LOGINFO("updateStatus %d\n",updateStatus);
         HdmiCecSinkImplementation::_instance->deviceList[header.from.toInt()].update(msg.version);
         if(!updateStatus)
         HdmiCecSinkImplementation::_instance->sendDeviceUpdateInfo(header.from.toInt());
       }
       void HdmiCecSinkProcessor::process (const SetMenuLanguage &msg, const Header &header)
       {
             LOGINFO("Command: SetMenuLanguage Language : %s \n",msg.language.toString().c_str());
       }
       void HdmiCecSinkProcessor::process (const GiveOSDName &msg, const Header &header)
       {
             LOGINFO("Command: GiveOSDName sending SetOSDName : %s\n",osdName.toString().c_str());
         if(header.to.toInt() == LogicalAddress::BROADCAST){
        LOGINFO("Ignore Broadcast messages, accepts only direct messages");
        return;
         }
             try
             { 
                 conn.sendToAsync(header.from, MessageEncoder().encode(SetOSDName(osdName)));
             } 
             catch(...)
             {
                 LOGWARN("Exception while sending SetOSDName");
             }
       }
       void HdmiCecSinkProcessor::process (const GivePhysicalAddress &msg, const Header &header)
       {
             LOGINFO("Command: GivePhysicalAddress\n");
             if (!(header.to == LogicalAddress(LogicalAddress::BROADCAST)))
             {
                 try
                 { 
                     LOGINFO(" sending ReportPhysicalAddress response physical_addr :%s logicalAddress :%x \n",physical_addr.toString().c_str(), logicalAddress.toInt());
                     conn.sendTo(LogicalAddress(LogicalAddress::BROADCAST), MessageEncoder().encode(ReportPhysicalAddress(physical_addr,logicalAddress.toInt())), 500);
                 } 
                 catch(...)
                 {
                    LOGWARN("Exception while sending ReportPhysicalAddress ");
                 }
             }
       }
       void HdmiCecSinkProcessor::process (const GiveDeviceVendorID &msg, const Header &header)
       {
         if(header.to == LogicalAddress(LogicalAddress::BROADCAST)){
        LOGINFO("Ignore Broadcast messages, accepts only direct messages");
        return;
         }
             try
             {
                 LOGINFO("Command: GiveDeviceVendorID sending VendorID response :%s\n",appVendorId.toString().c_str());
                 conn.sendToAsync(LogicalAddress(LogicalAddress::BROADCAST), MessageEncoder().encode(DeviceVendorID(appVendorId)));
             }
             catch(...)
             {
                 LOGWARN("Exception while sending DeviceVendorID");
             }

       }
       void HdmiCecSinkProcessor::process (const SetOSDString &msg, const Header &header)
       {
             LOGINFO("Command: SetOSDString OSDString : %s\n",msg.osdString.toString().c_str());
       }
       void HdmiCecSinkProcessor::process (const SetOSDName &msg, const Header &header)
       {
         bool updateStatus ;
             LOGINFO("Command: SetOSDName OSDName : %s\n",msg.osdName.toString().c_str());

		   	 std::string OSDName_string = msg.osdName.toString();
		   	 std::string value = "Command: SetOSDName OSDName : " + OSDName_string;
             t2_event_s("HDMI_DeviceInfo_split", (char*)value.c_str());
		   
         if(header.to.toInt() == LogicalAddress::BROADCAST){
        LOGINFO("Ignore Broadcast messages, accepts only direct messages");
        return;
         }

         HdmiCecSinkImplementation::_instance->addDevice(header.from.toInt());
         updateStatus = HdmiCecSinkImplementation::_instance->deviceList[header.from.toInt()].m_isOSDNameUpdated;
         LOGINFO("updateStatus %d\n",updateStatus);
         HdmiCecSinkImplementation::_instance->deviceList[header.from.toInt()].update(msg.osdName);
         if(HdmiCecSinkImplementation::_instance->deviceList[header.from.toInt()].m_isRequestRetry > 0 &&
            HdmiCecSinkImplementation::_instance->deviceList[header.from.toInt()].m_isRequested == CECDeviceParams::REQUEST_OSD_NAME) {
             HdmiCecSinkImplementation::_instance->deviceList[header.from.toInt()].m_isRequestRetry = 0;
         }
             if(!updateStatus)
         HdmiCecSinkImplementation::_instance->sendDeviceUpdateInfo(header.from.toInt());
       }
       void HdmiCecSinkProcessor::process (const RoutingChange &msg, const Header &header)
       {
             LOGINFO("Command: RoutingChange From : %s To: %s \n",msg.from.toString().c_str(),msg.to.toString().c_str());
       }
       void HdmiCecSinkProcessor::process (const RoutingInformation &msg, const Header &header)
       {
             LOGINFO("Command: RoutingInformation Routing Information to Sink : %s\n",msg.toSink.toString().c_str());
       }
       void HdmiCecSinkProcessor::process (const SetStreamPath &msg, const Header &header)
       {
             LOGINFO("Command: SetStreamPath Set Stream Path to Sink : %s\n",msg.toSink.toString().c_str());
       }
       void HdmiCecSinkProcessor::process (const GetMenuLanguage &msg, const Header &header)
       {
             LOGINFO("Command: GetMenuLanguage\n");
         if(header.to.toInt() == LogicalAddress::BROADCAST){
        LOGINFO("Ignore Broadcast messages, accepts only direct messages");
        return;
         }
             HdmiCecSinkImplementation::_instance->sendMenuLanguage();  
       }
       void HdmiCecSinkProcessor::process (const ReportPhysicalAddress &msg, const Header &header)
       {
         bool updateDeviceTypeStatus;
         bool updatePAStatus;
             LOGINFO("Command: ReportPhysicalAddress\n");
         if(!(header.to == LogicalAddress(LogicalAddress::BROADCAST))){
        LOGINFO("Ignore Direct messages, accepts only broadcast messages");
        return;
         }

         if(!HdmiCecSinkImplementation::_instance)
            return;
             HdmiCecSinkImplementation::_instance->addDevice(header.from.toInt());
         updateDeviceTypeStatus = HdmiCecSinkImplementation::_instance->deviceList[header.from.toInt()].m_isDeviceTypeUpdated;
             updatePAStatus   = HdmiCecSinkImplementation::_instance->deviceList[header.from.toInt()].m_isPAUpdated;
         LOGINFO("updateDeviceTypeStatus %d updatePAStatus %d \n",updateDeviceTypeStatus,updatePAStatus);
         std::string currentPA = HdmiCecSinkImplementation::_instance->deviceList[header.from.toInt()].m_physicalAddr.toString();
         std::string msgPA = msg.physicalAddress.toString();
         if(currentPA != msgPA && updatePAStatus){
                updatePAStatus= false;
                LOGINFO("There is a change in physical address from current PA %s to newly reported PA %s\n",currentPA.c_str(),msgPA.c_str());
             }
         HdmiCecSinkImplementation::_instance->deviceList[header.from.toInt()].update(msg.physicalAddress);
         HdmiCecSinkImplementation::_instance->deviceList[header.from.toInt()].update(msg.deviceType);
         if(HdmiCecSinkImplementation::_instance->deviceList[header.from.toInt()].m_isRequestRetry > 0 &&
            HdmiCecSinkImplementation::_instance->deviceList[header.from.toInt()].m_isRequested == CECDeviceParams::REQUEST_PHISICAL_ADDRESS) {
             HdmiCecSinkImplementation::_instance->deviceList[header.from.toInt()].m_isRequestRetry = 0;
         }
         HdmiCecSinkImplementation::_instance->updateDeviceChain(header.from, msg.physicalAddress);
         if (!updateDeviceTypeStatus || !updatePAStatus)
             HdmiCecSinkImplementation::_instance->sendDeviceUpdateInfo(header.from.toInt());
       }
       void HdmiCecSinkProcessor::process (const DeviceVendorID &msg, const Header &header)
       {
         bool updateStatus ;
             LOGINFO("Command: DeviceVendorID VendorID : %s\n",msg.vendorId.toString().c_str());
         if(!(header.to == LogicalAddress(LogicalAddress::BROADCAST))){
        LOGINFO("Ignore Direct messages, accepts only broadcast messages");
        return;
         }

         HdmiCecSinkImplementation::_instance->addDevice(header.from.toInt());
         updateStatus = HdmiCecSinkImplementation::_instance->deviceList[header.from.toInt()].m_isVendorIDUpdated;
             LOGINFO("updateStatus %d\n",updateStatus);
         HdmiCecSinkImplementation::_instance->deviceList[header.from.toInt()].update(msg.vendorId);
         if (!updateStatus)
             HdmiCecSinkImplementation::_instance->sendDeviceUpdateInfo(header.from.toInt());
       }
       void HdmiCecSinkProcessor::process (const GiveDevicePowerStatus &msg, const Header &header)
       {
             const int currentPowerState = powerState.load();
             LOGINFO("Command: GiveDevicePowerStatus sending powerState :%d \n", currentPowerState);
         if(header.to.toInt() == LogicalAddress::BROADCAST){
        LOGINFO("Ignore Broadcast messages, accepts only direct messages");
        return;
         }
             try
             { 
                 conn.sendTo(header.from, MessageEncoder().encode(ReportPowerStatus(PowerStatus(currentPowerState))));
             } 
             catch(...)
             {
                 LOGWARN("Exception while sending ReportPowerStatus");
             }
       }
       void HdmiCecSinkProcessor::process (const ReportPowerStatus &msg, const Header &header)
       {
       uint32_t  oldPowerStatus,newPowerStatus;
       if(header.to.toInt() == LogicalAddress::BROADCAST){
        LOGINFO("Ignore Broadcast messages, accepts only direct messages");
        return;
         }
           oldPowerStatus = HdmiCecSinkImplementation::_instance->deviceList[header.from.toInt()].m_powerStatus.toInt();
       HdmiCecSinkImplementation::_instance->addDevice(header.from.toInt());
       HdmiCecSinkImplementation::_instance->deviceList[header.from.toInt()].update(msg.status);
       newPowerStatus = HdmiCecSinkImplementation::_instance->deviceList[header.from.toInt()].m_powerStatus.toInt();
           if ((oldPowerStatus != newPowerStatus) )
       {
           HdmiCecSinkImplementation::_instance->sendDeviceUpdateInfo(header.from.toInt());
       }

           if((header.from.toInt() == LogicalAddress::AUDIO_SYSTEM) && (HdmiCecSinkImplementation::_instance->m_audioDevicePowerStatusRequested)) {
               HdmiCecSinkImplementation::_instance->reportAudioDevicePowerStatusInfo(header.from.toInt(), newPowerStatus);
           }

       }
       void HdmiCecSinkProcessor::process (const FeatureAbort &msg, const Header &header)
       {
             LOGINFO("Command: FeatureAbort opcode=%s, Reason = %s\n", msg.feature.toString().c_str(), msg.reason.toString().c_str());
         if(header.to.toInt() == LogicalAddress::BROADCAST){
        LOGINFO("Ignore Broadcast messages, accepts only direct messages");
        return;
         }

             if(header.from.toInt() < LogicalAddress::UNREGISTERED &&    
                     msg.reason.toInt()   == AbortReason::UNRECOGNIZED_OPCODE)
             {
                 switch(msg.feature.opCode())
                 {
                     case GET_CEC_VERSION :
                     {
                         /* If we get a Feature abort for CEC Version then default to 1.4b */
                         HdmiCecSinkImplementation::_instance->deviceList[header.from.toInt()].update(Version(Version::V_1_4));
                     }
                        break;
                    case GIVE_DEVICE_VENDOR_ID :
                     {
                         /* If we get a Feature abort for CEC Version then default to 1.4b */
                         HdmiCecSinkImplementation::_instance->deviceList[header.from.toInt()].update(VendorID((uint8_t *)"FA", 2));
                     }
                        break;

                    case GIVE_OSD_NAME :
                     {
                         HdmiCecSinkImplementation::_instance->deviceList[header.from.toInt()].update(OSDName(""));
                     }
                        break;

                    case GIVE_DEVICE_POWER_STATUS :
                    {
                        HdmiCecSinkImplementation::_instance->deviceList[header.from.toInt()].update(PowerStatus(PowerStatus::POWER_STATUS_FEATURE_ABORT));
                    }
                        break;
                 }

                HdmiCecSinkImplementation::_instance->deviceList[header.from.toInt()].m_featureAborts.push_back(msg);
             }

            LogicalAddress logicaladdress = header.from.toInt();
                        OpCode featureOpcode =  msg.feature;
            AbortReason abortReason = msg.reason;

                        /* Using std::move on variables passed to reportFeatureAbortEvent is ineffective since reportFeatureAbortEvent takes const reference parameters */
                        /* coverity[COPY_INSTEAD_OF_MOVE : FALSE] */ 
                        HdmiCecSinkImplementation::_instance->reportFeatureAbortEvent(logicaladdress,featureOpcode,abortReason);

                         if(msg.feature.opCode() == REQUEST_SHORT_AUDIO_DESCRIPTOR)
                 {
                            JsonArray audiodescriptor;
                            audiodescriptor.Add(0);
                HdmiCecSinkImplementation::_instance->Send_ShortAudioDescriptor_Event(std::move(audiodescriptor));
                        }

       }
       void HdmiCecSinkProcessor::process (const Abort &msg, const Header &header)
       {
             LOGINFO("Command: Abort\n");
          if (!(header.to == LogicalAddress(LogicalAddress::BROADCAST)))
             {
                AbortReason reason = AbortReason::UNRECOGNIZED_OPCODE;
                LogicalAddress logicaladdress =header.from.toInt();
                OpCode feature = msg.opCode();
                /* Using std::move on variables passed to sendFeatureAbort is ineffective since sendFeatureAbort takes const reference parameters */
                /* coverity[COPY_INSTEAD_OF_MOVE : FALSE] */
                HdmiCecSinkImplementation::_instance->sendFeatureAbort(logicaladdress, feature,reason);
         }
         else
         {
        LOGINFO("Command: Abort broadcast msg so ignore\n");
         }
       }
       void HdmiCecSinkProcessor::process (const Polling &msg, const Header &header)                                 {
             LOGINFO("Command: Polling\n");
       }

       void HdmiCecSinkProcessor::process (const InitiateArc &msg, const Header &header)
       {
        if((!(header.from.toInt() == 0x5)) || (header.to.toInt() == LogicalAddress::BROADCAST)){
                LOGINFO("Ignoring the message coming from addresses other than 0X5 or a broadcast message");
                return;
            }
            PhysicalAddress physical_addr_invalid = {0x0F,0x0F,0x0F,0x0F};
            PhysicalAddress physical_addr_arc_port = {0x0F,0x0F,0x0F,0x0F};

            LOGINFO("Command: INITIATE_ARC \n");
            if(!HdmiCecSinkImplementation::_instance || HdmiArcPortID == -1)
        return;

            if (HdmiArcPortID == 0 )
               physical_addr_arc_port = {0x01,0x00,0x00,0x00};
            if (HdmiArcPortID == 1 )
               physical_addr_arc_port = {0x02,0x00,0x00,0x00};
            if (HdmiArcPortID == 2 )
               physical_addr_arc_port = {0x03,0x00,0x00,0x00};

            if( (HdmiCecSinkImplementation::_instance->deviceList[0x5].m_physicalAddr.toString() == physical_addr_arc_port.toString()) || (HdmiCecSinkImplementation::_instance->deviceList[0x5].m_physicalAddr.toString() == physical_addr_invalid.toString()) ) {
                LOGINFO("Command: INITIATE_ARC InitiateArc success %s \n",HdmiCecSinkImplementation::_instance->deviceList[0x5].m_physicalAddr.toString().c_str());
                HdmiCecSinkImplementation::_instance->Process_InitiateArc();
            } else {
                LOGINFO("Command: INITIATE_ARC InitiateArc ignore %s \n",HdmiCecSinkImplementation::_instance->deviceList[0x5].m_physicalAddr.toString().c_str());
            }
       }
       void HdmiCecSinkProcessor::process (const TerminateArc &msg, const Header &header)
       {
       if((!(header.from.toInt() == 0x5)) || (header.to.toInt() == LogicalAddress::BROADCAST)){
            LOGINFO("Ignoring the message coming from addresses other than 0X5 or a broadcast message");
                return;
           }
           if(!HdmiCecSinkImplementation::_instance)
         return;
           HdmiCecSinkImplementation::_instance->Process_TerminateArc();
       }
       void HdmiCecSinkProcessor::process (const ReportShortAudioDescriptor  &msg, const Header &header)
       {
             LOGINFO("Command: ReportShortAudioDescriptor %s : %d \n",GetOpName(msg.opCode()),numberofdescriptor);
            HdmiCecSinkImplementation::_instance->Process_ShortAudioDescriptor_msg(msg);
       }

       void HdmiCecSinkProcessor::process (const SetSystemAudioMode &msg, const Header &header)
       {
             LOGINFO("Command: SetSystemAudioMode  %s audio status %d audio status is  %s \n",GetOpName(msg.opCode()),msg.status.toInt(),msg.status.toString().c_str());
          HdmiCecSinkImplementation::_instance->Process_SetSystemAudioMode_msg(msg);
       }
      void HdmiCecSinkProcessor::process (const ReportAudioStatus &msg, const Header &header)
       {
             LOGINFO("Command: ReportAudioStatus  %s audio Mute status %d  means %s  and current Volume level is %d \n",GetOpName(msg.opCode()),msg.status.getAudioMuteStatus(),msg.status.toString().c_str(),msg.status.getAudioVolume());
         if(header.to.toInt() == LogicalAddress::BROADCAST){
        LOGINFO("Ignore Broadcast messages, accepts only direct messages");
        return;
         }
             HdmiCecSinkImplementation::_instance->Process_ReportAudioStatus_msg(msg);
       }
      void HdmiCecSinkProcessor::process (const GiveFeatures &msg, const Header &header)
       {
            LOGINFO("Command: GiveFeatures \n");
            try
            {
            if(cecVersion == 2.0) {
            conn.sendToAsync(LogicalAddress(LogicalAddress::BROADCAST),MessageEncoder().encode(ReportFeatures(Version::V_2_0,allDevicetype,rcProfile,deviceFeatures)));
        }
            }
            catch(...)
            {
                LOGWARN("Exception while sending ReportFeatures");
            }
       }
      void HdmiCecSinkProcessor::process (const RequestCurrentLatency &msg, const Header &header)
       {
         LOGINFO("Command: Request Current Latency :%s, physical address: %s",GetOpName(msg.opCode()),msg.physicaladdress.toString().c_str());

         if(msg.physicaladdress.toString() == physical_addr.toString()) {
             HdmiCecSinkImplementation::_instance->setLatencyInfo();
         }
         else {
             LOGINFO("Physical Address does not match with TV's physical address");
             return;
         }
       }

      void HdmiCecSinkProcessor::process (const UserControlPressed &msg, const Header &header)
       {
             LOGINFO("Command: UserControlPressed message received from:%s command : %d \n",header.from.toString().c_str(),msg.uiCommand.toInt());
             HdmiCecSinkImplementation::_instance->SendKeyPressMsgEvent(header.from.toInt(),msg.uiCommand.toInt());
       }

      void HdmiCecSinkProcessor::process (const UserControlReleased &msg, const Header &header)
       {
             LOGINFO("Command: UserControlReleased message received from:%s \n",header.from.toString().c_str());
             HdmiCecSinkImplementation::_instance->SendKeyReleaseMsgEvent(header.from.toInt());
       }
//=========================================== HdmiCecSinkImplementation =========================================

       HdmiCecSinkImplementation::HdmiCecSinkImplementation()
        : deviceList()
        , hdmiInputs()
        , m_currentActiveSource(-1)
        , m_numberOfDevices(0)
        , m_audioDevicePowerStatusRequested(false)
        , logicalAddressDeviceType("None")
        , cecSettingEnabled(true)
        , cecOTPSettingEnabled(true)
        , cecEnableStatus(false)
        , hdmiCecAudioDeviceConnected(false)
        , m_isHdmiInConnected(false)
        , m_numofHdmiInput(0)
        , m_deviceType(0)
        , m_logicalAddressAllocated(LogicalAddress::UNREGISTERED)
        , m_pollThread()
        , m_pollThreadState(POLL_THREAD_STATE_NONE)
        , m_pollNextState(POLL_THREAD_STATE_NONE)
        , m_pollThreadExit(false)
        , m_sleepTime(0)
        , m_sendKeyEventThreadExit(false)
        , m_sendKeyEventThreadRun(false)
        , m_isAudioStatusInfoUpdated(false)
        , m_audioStatusReceived(false)
        , m_audioStatusTimerStarted(false)
        , m_sendKeyEventThread()
        , m_video_latency(DEFAULT_VIDEO_LATENCY)
        , m_latency_flags(DEFAULT_LATENCY_FLAGS)
        , m_audio_output_delay(DEFAULT_AUDIO_OUTPUT_DELAY)
        , m_arcRoutingThread()
        , m_currentArcRoutingState(ARC_STATE_ARC_TERMINATED)
        , m_arcstarting(false)
        , smConnection(nullptr)
        , m_connectedDevices()
        , msgProcessor(nullptr)
        , msgFrameListener(nullptr)
		, _userSettingsPlugin(nullptr)
		, _userSettingsNotification(*this)
        , _powerManagerPlugin()
        , _pwrMgrNotification(*this)
        , _registeredEventHandlers(false)
        {
            LOGWARN("Initializing HdmiCecSinkImplementation");
            _wakeNotificationThread = std::thread(&HdmiCecSinkImplementation::processPendingWakeNotifications, this);
        }

       HdmiCecSinkImplementation::~HdmiCecSinkImplementation()
       {
            if(_powerManagerPlugin)
            {
               _powerManagerPlugin->Unregister(_pwrMgrNotification.baseInterface<Exchange::IPowerManager::IModeChangedNotification>());
            }
            _registeredEventHandlers = false;

	   if(_userSettingsPlugin)
           {
                   _userSettingsPlugin->Unregister(&_userSettingsNotification);
                   _userSettingsPlugin->Release();
                   _userSettingsPlugin = nullptr;
           }
     
         CECDisable();
         std::vector<DeferredWakeNotification> pendingWakeNotifications;
         {
             std::lock_guard<std::mutex> lock(_deferredWakeNotificationMutex);
             _wakeNotificationThreadExit = true;
             pendingWakeNotifications.swap(_deferredWakeNotifications);
         }
         pendingWakeNotifications.clear();
         _deferredWakeNotificationCV.notify_all();
         if (_wakeNotificationThread.joinable()) {
             _wakeNotificationThread.join();
         }
         if (_powerManagerPlugin) {
             _powerManagerPlugin.Reset();
         }
         m_currentArcRoutingState = ARC_STATE_ARC_EXIT;
     
             m_semSignaltoArcRoutingThread.release();
     
             try
         {
         if (m_arcRoutingThread.joinable())
             m_arcRoutingThread.join();
         }
         catch(const std::system_error& e)
         {
         LOGERR("system_error exception in thread join %s", e.what());
         }
         catch(const std::exception& e)
         {
         LOGERR("exception in thread join %s", e.what());
         }
     
         {
             m_sendKeyEventThreadExit = true;
                 std::unique_lock<std::mutex> lk(m_sendKeyEventMutex);
                 m_sendKeyEventThreadRun = true;
                 m_sendKeyCV.notify_one();
             }
         
         try
         {
             if (m_sendKeyEventThread.joinable())
                 m_sendKeyEventThread.join();
         }
         catch(const std::system_error& e)
         {
             LOGERR("system_error exception in thread join %s", e.what());
         }
         catch(const std::exception& e)
         {
             LOGERR("exception in thread join %s", e.what());
         }
            device::Host::getInstance().UnRegister(baseInterface<device::Host::IHdmiInEvents>());
            HdmiCecSinkImplementation::_instance = nullptr;

             try
             {
                device::Manager::DeInitialize();
                LOGINFO("HdmiCecSink plugin device::Manager::DeInitialize success");
             }
             catch(const device::Exception& err)
             {
                LOGINFO("HdmiCecSink plugin device::Manager::DeInitialize failed");
                LOG_DEVICE_EXCEPTION0();
             }
       }

       Core::hresult HdmiCecSinkImplementation::Configure(PluginHost::IShell *service)
       {
           smConnection=NULL;
           {
               std::lock_guard<std::mutex> lock(_deferredWakeNotificationMutex);
               cecEnableStatus = false;
               _confirmedWakePowerState = PowerState::POWER_STATE_UNKNOWN;
               _tvInStandby = false;
               _cecShuttingDown = true;
           }
           m_numberOfDevices = 0;
           m_logicalAddressAllocated = LogicalAddress::UNREGISTERED;
           m_currentActiveSource = -1;
           m_isHdmiInConnected = false;
           hdmiCecAudioDeviceConnected = false;
           m_isAudioStatusInfoUpdated = false;
           m_audioStatusReceived = false;
           m_audioStatusTimerStarted = false;
           m_audioDevicePowerStatusRequested = false;
           m_pollNextState = POLL_THREAD_STATE_NONE;
           m_pollThreadState = POLL_THREAD_STATE_NONE;
           m_video_latency = DEFAULT_VIDEO_LATENCY;
           m_latency_flags = DEFAULT_LATENCY_FLAGS ;
           m_audio_output_delay = DEFAULT_AUDIO_OUTPUT_DELAY;

           logicalAddressDeviceType = "None";
           logicalAddress = 0xFF;

           HdmiCecSinkImplementation::_instance = this;
           InitializePowerManager(service);

           try
           {
                device::Manager::Initialize();
                LOGINFO("HdmiCecSink plugin device::Manager::Initialize success");
           }
           catch(const device::Exception& err)
           {
                LOGINFO("HdmiCecSink plugin device::Manager::Initialize failed");
                LOG_DEVICE_EXCEPTION0();
                HdmiCecSinkImplementation::_instance = nullptr;
                return Core::ERROR_GENERAL;
           }

           // load persistence setting
           loadSettings();
           device::Host::getInstance().Register(baseInterface<device::Host::IHdmiInEvents>(), "WPE::CecSink");

           m_sendKeyEventThreadExit = false;
           m_sendKeyEventThread = std::thread(threadSendKeyEvent);

		   /* marking as intended*/
           /* coverity[MISSING_LOCK : FALSE] */
           m_currentArcRoutingState = ARC_STATE_ARC_TERMINATED;
           m_semSignaltoArcRoutingThread.acquire();
           m_arcRoutingThread = std::thread(threadArcRouting);

           m_audioStatusDetectionTimer.connect( std::bind( &HdmiCecSinkImplementation::audioStatusTimerFunction, this ) );
           m_audioStatusDetectionTimer.setSingleShot(true);
           m_arcStartStopTimer.connect( std::bind( &HdmiCecSinkImplementation::arcStartStopTimerFunction, this ) );
           m_arcStartStopTimer.setSingleShot(true);

            // get power state:
            uint32_t res = Core::ERROR_GENERAL;
            PowerState pwrStateCur = WPEFramework::Exchange::IPowerManager::POWER_STATE_UNKNOWN;
            PowerState pwrStatePrev = WPEFramework::Exchange::IPowerManager::POWER_STATE_UNKNOWN;

            ASSERT (_powerManagerPlugin);
            if (_powerManagerPlugin) {
                uint64_t observedNotificationSequence = 0;
                {
                    std::lock_guard<std::mutex> lock(_deferredWakeNotificationMutex);
                    observedNotificationSequence = _powerModeNotificationSequence;
                }
                res = _powerManagerPlugin->GetPowerState(pwrStateCur, pwrStatePrev);
                {
                    std::lock_guard<std::mutex> lock(_deferredWakeNotificationMutex);
                    if (Core::ERROR_NONE == res &&
                        observedNotificationSequence == _powerModeNotificationSequence) {
                        _confirmedWakePowerState = pwrStateCur;
                        devicePowerState.store(pwrStateCur);
                        _tvInStandby = pwrStateCur != WPEFramework::Exchange::IPowerManager::POWER_STATE_ON;
                        powerState.store((pwrStateCur == WPEFramework::Exchange::IPowerManager::POWER_STATE_ON)
                            ? DEVICE_POWER_STATE_ON : DEVICE_POWER_STATE_OFF);
                    }
                }
                if (Core::ERROR_NONE == res) {
                    const int reportedPowerState =
                        pwrStateCur == WPEFramework::Exchange::IPowerManager::POWER_STATE_ON
                            ? DEVICE_POWER_STATE_ON : DEVICE_POWER_STATE_OFF;
                    LOGINFO("Current state is PowerManagerPlugin: (%d) powerState :%d \n",
                        pwrStateCur, reportedPowerState);
                }
            }

            try
            {
               m_numofHdmiInput = device::HdmiInput::getInstance().getNumberOfInputs();
               LOGINFO("HdmiCecSink plugin m_numofHdmiInput %d", m_numofHdmiInput);
            }
            catch(const device::Exception& err)
            {
               LOGINFO("HdmiCecSink plugin device::HdmiInput::getInstance().getNumberOfInputs failed so defaulting to 3");
               m_numofHdmiInput = 3;
               LOG_DEVICE_EXCEPTION0();
            }

            LOGINFO("initalize inputs \n");

           for (int i = 0; i < m_numofHdmiInput; i++){
                HdmiPortMap hdmiPort((uint8_t)i);
                LOGINFO(" Add to vector [%d] \n", i);
                hdmiInputs.push_back(std::move(hdmiPort));
            }

            LOGINFO("Check the HDMI State \n");

            CheckHdmiInState();
            if (cecSettingEnabled)
            {
               try
               {
                   CECEnable();
               }
               catch(...)
               {
                   LOGWARN("Exception while enabling CEC settings .\r\n");
               }
            }
            getCecVersion();

	    _userSettingsPlugin = service->QueryInterfaceByCallsign<Exchange::IUserSettings>("org.rdk.UserSettings");
            if (nullptr == _userSettingsPlugin) {
                LOGERR("Failed to get UserSettings interface");
            }
           else
           {
			       _userSettingsPlugin->Register(&_userSettingsNotification);
                   LOGINFO("Successfully registered for UserSettings notifications");

                   string presentationLanguage, isoLang;
                   uint32_t status = _userSettingsPlugin->GetPresentationLanguage(presentationLanguage);
                   if (status == Core::ERROR_NONE) {
					   isoLang = mapToIso639_2(presentationLanguage);
					   LOGINFO("Successfully retrieved the Presentation language from the userSettings plugin - BCP47: %s, ISO 639-2: %s", presentationLanguage.c_str(), isoLang.c_str());
					   setCurrentLanguage(Language(isoLang.data()));
					   sendMenuLanguage();
                   }
                   else {
                           LOGERR("Failed to get presentation language: %u", status);
                   }
           }

            LOGINFO(" HdmiCecSinkImplementation plugin Initialize completed \n");
            return Core::ERROR_NONE;

       }

       Core::hresult HdmiCecSinkImplementation::Register(Exchange::IHdmiCecSink::INotification* notification)
        {
            LOGINFO("Register");
            if(notification != nullptr){
                _adminLock.Lock();
                if(std::find(_hdmiCecSinkNotifications.begin(), _hdmiCecSinkNotifications.end(), notification) == _hdmiCecSinkNotifications.end())
                {
                    _hdmiCecSinkNotifications.push_back(notification);
                    _notificationRegistrations.emplace(
                        notification, std::make_shared<NotificationRegistration>());
                    notification->AddRef();
                }
                else
                {
                    LOGERR("Same notification is registered already");
                }
                _adminLock.Unlock();
            }

            return Core::ERROR_NONE;
        }

        Core::hresult HdmiCecSinkImplementation::Unregister(Exchange::IHdmiCecSink::INotification* notification)
        {
            LOGINFO("Unregister");
            if(notification != nullptr){
                bool removed = false;
                std::shared_ptr<NotificationRegistration> registration;
                _adminLock.Lock();
                std::list<Exchange::IHdmiCecSink::INotification*>::iterator index = std::find(_hdmiCecSinkNotifications.begin(), _hdmiCecSinkNotifications.end(), notification);
                if(index != _hdmiCecSinkNotifications.end())
                {
                    _hdmiCecSinkNotifications.erase(index);
                    auto registrationEntry = _notificationRegistrations.find(notification);
                    if (registrationEntry != _notificationRegistrations.end()) {
                        registration = registrationEntry->second;
                        _notificationRegistrations.erase(registrationEntry);
                    }
                    removed = true;
                }
                else
                {
                    LOGERR("Notification is not registered");
                }
                _adminLock.Unlock();
                if (removed) {
                    if (registration) {
                        std::unique_lock<std::mutex> callbackLock(registration->mutex);
                        const auto selfCallbacks = registration->callbacksByThread.find(std::this_thread::get_id());
                        const std::size_t callbacksOnThisThread = selfCallbacks == registration->callbacksByThread.end()
                            ? 0 : selfCallbacks->second;
                        registration->condition.wait(callbackLock, [&registration, callbacksOnThisThread]() {
                            return registration->activeCallbacks <= callbacksOnThisThread;
                        });
                    }
                    notification->Release();
                }
            }

            return Core::ERROR_NONE;
        }

        void HdmiCecSinkImplementation::InitializePowerManager(PluginHost::IShell *service)
        {
            _powerManagerPlugin = PowerManagerInterfaceBuilder(_T("org.rdk.PowerManager"))
                                    .withIShell(service)
                                    .withRetryIntervalMS(200)
                                    .withRetryCount(25)
                                    .createInterface();
            registerEventHandlers();

            if (_powerManagerPlugin) {
                uint64_t observedNotificationSequence = 0;
                {
                    std::lock_guard<std::mutex> lock(_deferredWakeNotificationMutex);
                    observedNotificationSequence = _powerModeNotificationSequence;
                }

                PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
                PowerState previousState = PowerState::POWER_STATE_UNKNOWN;
                const uint32_t status = _powerManagerPlugin->GetPowerState(currentState, previousState);
                {
                    std::lock_guard<std::mutex> lock(_deferredWakeNotificationMutex);
                    if (observedNotificationSequence == _powerModeNotificationSequence) {
                        if (status == Core::ERROR_NONE) {
                            _confirmedWakePowerState = currentState;
                            _tvInStandby = currentState != PowerState::POWER_STATE_ON;
                            powerState.store(currentState == PowerState::POWER_STATE_ON
                                ? DEVICE_POWER_STATE_ON : DEVICE_POWER_STATE_OFF);
                            devicePowerState.store(currentState);
                        } else {
                            _confirmedWakePowerState = PowerState::POWER_STATE_UNKNOWN;
                            _tvInStandby = false;
                        }
                    }
                    ++_wakeNotificationSequence;
                }
                if (status != Core::ERROR_NONE) {
                    LOGWARN("GetPowerState failed while initializing deferred CEC wake state: %u", status);
                }
                _deferredWakeNotificationCV.notify_all();
            }
        }
       void HdmiCecSinkImplementation::registerEventHandlers()
       {
           ASSERT (_powerManagerPlugin);

           if(!_registeredEventHandlers && _powerManagerPlugin) {
               _registeredEventHandlers = true;
               _powerManagerPlugin->Register(_pwrMgrNotification.baseInterface<Exchange::IPowerManager::IModeChangedNotification>());
           }
       }

       void HdmiCecSinkImplementation::OnHdmiInEventHotPlug(dsHdmiInPort_t port, bool isConnected)
       {
           if(!HdmiCecSinkImplementation::_instance)
               return;

           LOGINFO("Received HdmiCecSink::OnHdmiInEventHotPlug event port: %d isConnected: %d \r\n", port, isConnected);
           HdmiCecSinkImplementation::_instance->onHdmiHotPlug((int) port, isConnected);
       }

       HdmiCecSinkImplementation::NotificationSnapshot HdmiCecSinkImplementation::snapshotNotifications() const
       {
           struct AdminLockGuard {
               explicit AdminLockGuard(Core::CriticalSection& adminLock)
                   : lock(adminLock)
               {
                   lock.Lock();
               }
               ~AdminLockGuard()
               {
                   lock.Unlock();
               }
               Core::CriticalSection& lock;
           };

           NotificationSnapshot snapshot;
           AdminLockGuard lock(_adminLock);
           snapshot.subscribers.assign(_hdmiCecSinkNotifications.begin(), _hdmiCecSinkNotifications.end());
           for (auto* subscriber : snapshot.subscribers) {
               subscriber->AddRef();
               ++snapshot.retainedSubscribers;
           }
           return snapshot;
       }

       std::shared_ptr<HdmiCecSinkImplementation::NotificationRegistration>
       HdmiCecSinkImplementation::beginNotificationCallback(
           Exchange::IHdmiCecSink::INotification* notification)
       {
           struct AdminLockGuard {
               explicit AdminLockGuard(Core::CriticalSection& adminLock)
                   : lock(adminLock)
               {
                   lock.Lock();
               }
               ~AdminLockGuard()
               {
                   lock.Unlock();
               }
               Core::CriticalSection& lock;
           };

           AdminLockGuard lock(_adminLock);
           if (std::find(_hdmiCecSinkNotifications.begin(),
               _hdmiCecSinkNotifications.end(), notification) == _hdmiCecSinkNotifications.end()) {
               return nullptr;
           }

           const auto found = _notificationRegistrations.find(notification);
           if (found == _notificationRegistrations.end()) {
               return nullptr;
           }

           auto registration = found->second;
           {
               std::lock_guard<std::mutex> callbackLock(registration->mutex);
               ++registration->activeCallbacks;
               ++registration->callbacksByThread[std::this_thread::get_id()];
           }
           return registration;
       }

       void HdmiCecSinkImplementation::finishNotificationCallback(
           const std::shared_ptr<NotificationRegistration>& registration)
       {
           {
               std::lock_guard<std::mutex> lock(registration->mutex);
               --registration->activeCallbacks;
               auto threadCallbacks = registration->callbacksByThread.find(std::this_thread::get_id());
               if (threadCallbacks != registration->callbacksByThread.end()) {
                   if (--threadCallbacks->second == 0) {
                       registration->callbacksByThread.erase(threadCallbacks);
                   }
               }
           }
           registration->condition.notify_all();
       }

       HdmiCecSinkImplementation::WakeEligibility HdmiCecSinkImplementation::getWakeEligibility(const int logicalAddress) const
       {
           std::lock_guard<std::mutex> lock(_deferredWakeNotificationMutex);
           if (!cecEnableStatus || _cecShuttingDown) {
               return {false, _cecWakeSession};
           }
           const int tvLogicalAddress = m_logicalAddressAllocated;
           const bool validAddress = logicalAddress >= 0 && logicalAddress < 16 &&
               tvLogicalAddress >= 0 && tvLogicalAddress < 16;
           const bool eligible = validAddress && _tvInStandby &&
               deviceList[logicalAddress].m_isDevicePresent;
           return {eligible, _cecWakeSession};
       }

       void HdmiCecSinkImplementation::queueWakeupFromStandby(const int logicalAddress, const WakeEligibility& eligibility)
       {
           if (!eligibility.eligible) {
               return;
           }

           {
               std::lock_guard<std::mutex> lock(_deferredWakeNotificationMutex);
               if (_wakeNotificationThreadExit || _cecShuttingDown || !cecEnableStatus ||
                   eligibility.session != _cecWakeSession) {
                   return;
               }

               const auto now = std::chrono::steady_clock::now();
               const auto duplicate = std::find_if(
                   _deferredWakeNotifications.begin(), _deferredWakeNotifications.end(),
                   [logicalAddress, &eligibility](const DeferredWakeNotification& pending) {
                       return pending.logicalAddress == logicalAddress && pending.session == eligibility.session;
                   });
               const auto generation = ++_wakeNotificationSequence;
               if (duplicate == _deferredWakeNotifications.end()) {
                   _deferredWakeNotifications.push_back({
                       logicalAddress,
                       eligibility.session,
                       generation,
                       now + std::chrono::milliseconds(1500),
                       std::make_shared<WakeDelivery>()
                   });
               } else {
                   duplicate->generation = generation;
                   duplicate->deadline = now + std::chrono::milliseconds(1500);
               }
           }

           _deferredWakeNotificationCV.notify_one();
       }

       void HdmiCecSinkImplementation::invalidateWakeSession()
       {
           std::vector<DeferredWakeNotification> canceledNotifications;
           {
               std::lock_guard<std::mutex> lock(_deferredWakeNotificationMutex);
               if (!_cecShuttingDown) {
                   _cecShuttingDown = true;
                   ++_cecWakeSession;
               }
               canceledNotifications.swap(_deferredWakeNotifications);
               ++_wakeNotificationSequence;
           }
           _deferredWakeNotificationCV.notify_all();
       }

       bool HdmiCecSinkImplementation::isWakeRequestCurrentLocked(
           const DeferredWakeNotification& notification) const
       {
           if (_wakeNotificationThreadExit || _cecShuttingDown || !cecEnableStatus ||
               notification.session != _cecWakeSession ||
               notification.deadline <= std::chrono::steady_clock::now()) {
               return false;
           }

           return std::any_of(_deferredWakeNotifications.begin(), _deferredWakeNotifications.end(),
               [&notification](const DeferredWakeNotification& pending) {
                   return pending.logicalAddress == notification.logicalAddress &&
                       pending.session == notification.session &&
                       pending.generation == notification.generation;
               });
       }

       bool HdmiCecSinkImplementation::canDispatchWakeLocked(const DeferredWakeNotification& notification) const
       {
           return isWakeRequestCurrentLocked(notification) &&
               _confirmedWakePowerState != PowerState::POWER_STATE_UNKNOWN &&
               _confirmedWakePowerState != PowerState::POWER_STATE_STANDBY_DEEP_SLEEP;
       }

       bool HdmiCecSinkImplementation::confirmWakePowerState(const DeferredWakeNotification& notification)
       {
           uint64_t observedNotificationSequence = 0;
           {
               std::lock_guard<std::mutex> lock(_deferredWakeNotificationMutex);
               if (!isWakeRequestCurrentLocked(notification)) {
                   return false;
               }
               observedNotificationSequence = _powerModeNotificationSequence;
           }

           if (!_powerManagerPlugin) {
               LOGWARN("PowerManager interface unavailable while confirming deferred CEC wake");
               return false;
           }

           PowerState currentState = PowerState::POWER_STATE_UNKNOWN;
           PowerState previousState = PowerState::POWER_STATE_UNKNOWN;
           const uint32_t status = _powerManagerPlugin->GetPowerState(currentState, previousState);
           if (status != Core::ERROR_NONE || currentState == PowerState::POWER_STATE_UNKNOWN) {
               LOGWARN("GetPowerState failed while confirming deferred CEC wake: %u", status);
               return false;
           }

           std::lock_guard<std::mutex> lock(_deferredWakeNotificationMutex);
           if (observedNotificationSequence != _powerModeNotificationSequence) {
               return false;
           }
           _confirmedWakePowerState = currentState;
           _tvInStandby = currentState != PowerState::POWER_STATE_ON;
           powerState.store(currentState == PowerState::POWER_STATE_ON
               ? DEVICE_POWER_STATE_ON : DEVICE_POWER_STATE_OFF);
           devicePowerState.store(currentState);
           return canDispatchWakeLocked(notification);
       }

       void HdmiCecSinkImplementation::processPendingWakeNotifications()
       {
           std::unique_lock<std::mutex> lock(_deferredWakeNotificationMutex);
           while (!_wakeNotificationThreadExit) {
               if (_deferredWakeNotifications.empty()) {
                   _deferredWakeNotificationCV.wait(lock, [this]() {
                       return _wakeNotificationThreadExit || !_deferredWakeNotifications.empty();
                   });
                   continue;
               }

               std::vector<std::shared_ptr<WakeDelivery>> retiredDeliveries;
               const auto now = std::chrono::steady_clock::now();
               const auto shouldRetire = [this, now](const DeferredWakeNotification& pending) {
                   const bool invalidSession = pending.session != _cecWakeSession ||
                       _cecShuttingDown || !cecEnableStatus;
                   return invalidSession || pending.deadline <= now;
               };
               for (const auto& pending : _deferredWakeNotifications) {
                   if (shouldRetire(pending)) {
                       retiredDeliveries.push_back(pending.delivery);
                   }
               }
               _deferredWakeNotifications.erase(
                   std::remove_if(_deferredWakeNotifications.begin(), _deferredWakeNotifications.end(),
                       shouldRetire),
                   _deferredWakeNotifications.end());

               if (_deferredWakeNotifications.empty()) {
                   if (!retiredDeliveries.empty()) {
                       lock.unlock();
                       retiredDeliveries.clear();
                       lock.lock();
                   }
                   continue;
               }

               if (!retiredDeliveries.empty()) {
                   lock.unlock();
                   retiredDeliveries.clear();
                   lock.lock();
                   continue;
               }

               auto pending = _deferredWakeNotifications;
               const uint64_t observedSequence = _wakeNotificationSequence;
               lock.unlock();
               for (const auto& notification : pending) {
                   if (notifyWakeupFromStandby(notification)) {
                       lock.lock();
                       _deferredWakeNotifications.erase(
                           std::remove_if(_deferredWakeNotifications.begin(), _deferredWakeNotifications.end(),
                               [&notification](const DeferredWakeNotification& queued) {
                                   return queued.logicalAddress == notification.logicalAddress &&
                                       queued.session == notification.session &&
                                       queued.generation == notification.generation;
                               }),
                           _deferredWakeNotifications.end());
                       lock.unlock();
                   }
               }
               pending.clear();
               lock.lock();

               if (observedSequence != _wakeNotificationSequence) {
                   continue;
               }

               if (_deferredWakeNotifications.empty()) {
                   continue;
               }

               const auto nextDeadline = std::min_element(
                   _deferredWakeNotifications.begin(), _deferredWakeNotifications.end(),
                   [](const DeferredWakeNotification& left, const DeferredWakeNotification& right) {
                       return left.deadline < right.deadline;
                   })->deadline;
               const auto nextCheck = std::min(nextDeadline,
                       std::chrono::steady_clock::now() + std::chrono::milliseconds(50));
               _deferredWakeNotificationCV.wait_until(lock, nextCheck, [this, observedSequence]() {
                       return _wakeNotificationThreadExit || _wakeNotificationSequence != observedSequence;
               });
           }
       }

       void HdmiCecSinkImplementation::onPresentationLanguageChanged(const string& presentationLanguage)
       {
           if(!HdmiCecSinkImplementation::_instance)
               return;
		   
		   string isoLang = mapToIso639_2(presentationLanguage);
		   LOGINFO("OnPresentationLanguageChanged - language BCP47: %s, ISO 639-2: %s", presentationLanguage.c_str(), isoLang.c_str());
		   setCurrentLanguage(Language(isoLang.data()));
           sendMenuLanguage();
       }

       void HdmiCecSinkImplementation::onPowerModeChanged(const PowerState &currentState, const PowerState &newState)
       {
            if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }

            LOGINFO("Event IARM_BUS_PWRMGR_EVENT_MODECHANGED: State Changed %d -- > %d\r",
                    currentState, newState);
            bool cecEnabled = false;
            int logicalAddress = LogicalAddress::UNREGISTERED;
            {
                std::lock_guard<std::mutex> lock(_instance->_deferredWakeNotificationMutex);
                devicePowerState.store(newState);
                ++_instance->_wakeNotificationSequence;
                ++_instance->_powerModeNotificationSequence;
                _instance->_confirmedWakePowerState = newState;
                if(newState == WPEFramework::Exchange::IPowerManager::POWER_STATE_ON) {
                    powerState.store(DEVICE_POWER_STATE_ON);
                } else {
                    powerState.store(DEVICE_POWER_STATE_OFF);
                }
                _instance->_tvInStandby = newState != WPEFramework::Exchange::IPowerManager::POWER_STATE_ON;
                cecEnabled = _instance->cecEnableStatus;
                if (cecEnabled) {
                    logicalAddress = _instance->m_logicalAddressAllocated;
                }
                if (cecEnabled && logicalAddress != LogicalAddress::UNREGISTERED) {
                    _instance->deviceList[logicalAddress].m_powerStatus = PowerStatus(powerState.load());
                }
            }
            LOGWARN(" m_logicalAddressAllocated 0x%x CEC enable status %d \n", logicalAddress, cecEnabled);
            _instance->_deferredWakeNotificationCV.notify_all();
            if(newState != WPEFramework::Exchange::IPowerManager::POWER_STATE_ON)
            {
                    /* marking as intended*/
                    /* coverity[MISSING_LOCK : FALSE] */
                    if((_instance->m_currentArcRoutingState == ARC_STATE_REQUEST_ARC_INITIATION) || (_instance->m_currentArcRoutingState == ARC_STATE_ARC_INITIATED))
                    {
                        LOGINFO("%s: Stop ARC \n",__FUNCTION__);
                        _instance->stopArc();
            }

                }
                if (cecEnabled)
            {
                if ( logicalAddress != LogicalAddress::UNREGISTERED )
            {
                if (currentState == WPEFramework::Exchange::IPowerManager::POWER_STATE_ON &&
                    newState != WPEFramework::Exchange::IPowerManager::POWER_STATE_ON)
                {
                   /*  reset the current active source when TV on going to standby */
                                   HdmiCecSinkImplementation::_instance->m_currentActiveSource = -1;
                }
                                        /* Initiate a ping straight away */
                                        HdmiCecSinkImplementation::_instance->m_pollNextState = POLL_THREAD_STATE_PING;
                                        HdmiCecSinkImplementation::_instance->m_ThreadExitCV.notify_one();
            }
            }
            else
            {
            LOGWARN("CEC not Enabled\n");
            }

       }


      void HdmiCecSinkImplementation::sendStandbyMessage()
      {
              if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }
          std::lock_guard<std::recursive_mutex> connectionLock(_instance->_connectionMutex);
          if(!(HdmiCecSinkImplementation::_instance->smConnection))
              return;
            if ( _instance->m_logicalAddressAllocated == LogicalAddress::UNREGISTERED){
                LOGERR("Logical Address NOT Allocated Or its not valid");
                return;
            }

            _instance->smConnection->sendTo(LogicalAddress(LogicalAddress::BROADCAST), MessageEncoder().encode(Standby()), 1000);
       }

       void HdmiCecSinkImplementation::onHdmiHotPlug(int portId , int connectStatus)
       {
            LOGINFO("onHdmiHotPlug Status : %d ", connectStatus);
                        if(!connectStatus)
                        {
                            LOGINFO(" removeDevice port: %d Logical address :%d  \r\n",portId,hdmiInputs[portId].m_logicalAddr.toInt() );
                            _instance->removeDevice(hdmiInputs[portId].m_logicalAddr.toInt());
                        }
            CheckHdmiInState();

          if(cecEnableStatus.load()) {
              LOGINFO("cecEnableStatus : %d Trigger CEC Ping !!! \n", cecEnableStatus.load());
              m_pollNextState = POLL_THREAD_STATE_PING;
              m_ThreadExitCV.notify_one();
          }
          if( HdmiArcPortID >= 0 ) {
              updateArcState();  
          }
          return;
       }
       void HdmiCecSinkImplementation::updateArcState()
       {
           std::lock_guard<std::mutex> lock(_instance->m_arcRoutingStateMutex);
           if ( m_currentArcRoutingState != ARC_STATE_ARC_TERMINATED )
           {
            if (!(hdmiInputs[HdmiArcPortID].m_isConnected))
            {
                m_currentArcRoutingState = ARC_STATE_ARC_TERMINATED;
            }
            else
            {
                LOGINFO("updateArcState :not updating ARC state current arc state %d ",m_currentArcRoutingState);
            }
           } 
      }
      void HdmiCecSinkImplementation::arcStartStopTimerFunction()
      {
        JsonObject params;

        if (m_arcstarting)
        {
            LOGINFO("arcStartStopTimerFunction ARC start timer expired");
            LOGINFO("notify_device setting that Initiate ARC failed to get the ARC_STATE_ARC_INITIATED state\n");
            params["status"] = string("failure");
            std::list<Exchange::IHdmiCecSink::INotification*>::const_iterator index(_hdmiCecSinkNotifications.begin());
            while (index != _hdmiCecSinkNotifications.end()) {
                (*index)->ArcInitiationEvent("failure");
                index++;
            }
        }
        else
        {
            LOGINFO("arcStartStopTimerFunction ARC stop timer expired");
            LOGINFO("notify_device setting that Terminate  ARC failed to get the ARC_STATE_ARC_TERMINATED state\n");
            std::list<Exchange::IHdmiCecSink::INotification*>::const_iterator index(_hdmiCecSinkNotifications.begin());
            while (index != _hdmiCecSinkNotifications.end()) {
                (*index)->ArcTerminationEvent("failure");
                index++;
            }
        }
        /* bring the state machine to the clean state for a new start */ 
        std::lock_guard<std::mutex> lock(_instance->m_arcRoutingStateMutex);
        m_currentArcRoutingState = ARC_STATE_ARC_TERMINATED;
      }
       void  HdmiCecSinkImplementation::Send_ShortAudioDescriptor_Event(JsonArray audiodescriptor)
       {

            LOGINFO("Notify the DS ");
            string shortAudioDescriptors;

            if (!audiodescriptor.ToString(shortAudioDescriptors)) {
                LOGERR("Failed to  stringify JsonArray");
            }
            std::list<Exchange::IHdmiCecSink::INotification*>::const_iterator index(_hdmiCecSinkNotifications.begin());
            while (index != _hdmiCecSinkNotifications.end()) {
                (*index)->ShortAudiodescriptorEvent(shortAudioDescriptors);
                index++;
            }
       }

       void HdmiCecSinkImplementation::Process_ShortAudioDescriptor_msg(const ReportShortAudioDescriptor  &msg)
       {
        uint8_t numberofdescriptor = msg.numberofdescriptor;
        uint32_t descriptor =0;
        JsonArray audiodescriptor;

        if (numberofdescriptor)
            {
         for( uint8_t  i=0; i < numberofdescriptor; i++)
            {
               descriptor = msg.shortAudioDescriptor[i].getAudiodescriptor();

           LOGINFO("descriptor%d 0x%x\n",i,descriptor);
           audiodescriptor.Add(descriptor);

        }
        }
        else
        {
            audiodescriptor.Add(descriptor);
        }
       HdmiCecSinkImplementation::_instance->Send_ShortAudioDescriptor_Event(std::move(audiodescriptor));
        }

       void HdmiCecSinkImplementation::updateCurrentLatency(int videoLatency, bool lowLatencyMode,int audioOutputCompensated, int audioOutputDelay = 0)
        {
        uint8_t latencyFlags = 0;
        latencyFlags = ((lowLatencyMode & 0x1) << 2) | (audioOutputCompensated & 0x3);
        LOGINFO("Video Latency : %d , Low Latency Mode : %d ,Audio Output Compensated value : %d , Audio Output Delay : %d , Latency Flags: %d ", videoLatency, lowLatencyMode, audioOutputCompensated, audioOutputDelay, latencyFlags);
        m_video_latency = (videoLatency/2) + 1;
        m_latency_flags = latencyFlags;
        m_audio_output_delay = (audioOutputDelay/2) + 1;
        setLatencyInfo();
        }

        void HdmiCecSinkImplementation::setLatencyInfo()
        {
        if(!HdmiCecSinkImplementation::_instance)
            return;

        std::lock_guard<std::recursive_mutex> connectionLock(_instance->_connectionMutex);
        if(!(_instance->smConnection))
        return;

        LOGINFO("Send Report Current Latency message \n");
        _instance->smConnection->sendTo(LogicalAddress::BROADCAST,MessageEncoder().encode(ReportCurrentLatency(physical_addr,m_video_latency,m_latency_flags,m_audio_output_delay)));

        }

       void HdmiCecSinkImplementation::Process_SetSystemAudioMode_msg(const SetSystemAudioMode &msg)
        {
            if(!HdmiCecSinkImplementation::_instance)
               return;

            //DD: Check cecSettingEnabled to prevent race conditions which gives immediate UI setting status
            //SetSystemAudioMode message may come from AVR/Soundbar while CEC disable is in-progress
            if ( cecSettingEnabled != true  )
            {
                 LOGINFO("Process SetSystemAudioMode from Audio device: Cec is disabled-> EnableCEC first");
                 return;
            }

        /* marking as intended*/
        /* coverity[MISSING_LOCK : FALSE] */
        if ( (msg.status.toInt() == SYSTEM_AUDIO_MODE_OFF) && (m_currentArcRoutingState == ARC_STATE_ARC_INITIATED))
            {
                /* ie system audio mode off -> amplifier goign to standby but still ARC is in initiated state,stop ARC and 
                 bring the ARC state machine to terminated state*/
                LOGINFO("system audio mode off message but arc is not in terminated state so stopping ARC");
                stopArc();

            }

        if (msg.status.toInt() == SYSTEM_AUDIO_MODE_ON) {
            const int currentPowerState = powerState.load();
            LOGINFO("panel power state is %s", currentPowerState ? "Off" : "On");
            if (currentPowerState == DEVICE_POWER_STATE_ON ) {
                LOGINFO("Notifying system audio mode ON event");
                std::list<Exchange::IHdmiCecSink::INotification*>::const_iterator index(_hdmiCecSinkNotifications.begin());
                while (index != _hdmiCecSinkNotifications.end()) {
                    (*index)->SetSystemAudioModeEvent(msg.status.toString());
                    index++;
                }
        } else {
            LOGINFO("Not notifying system audio mode ON event");
        }
        } else {
            LOGINFO("Notifying system audio Mode OFF event");
            std::list<Exchange::IHdmiCecSink::INotification*>::const_iterator index(_hdmiCecSinkNotifications.begin());
            while (index != _hdmiCecSinkNotifications.end()) {
                (*index)->SetSystemAudioModeEvent(msg.status.toString());
                index++;
            }
        }
         }
         void HdmiCecSinkImplementation::Process_ReportAudioStatus_msg(const ReportAudioStatus msg)
         {
            if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }
            if (m_audioStatusTimerStarted)
            {
                m_audioStatusReceived = true;
                m_isAudioStatusInfoUpdated = true;
                m_audioStatusTimerStarted = false;
                if (m_audioStatusDetectionTimer.isActive())
                {
                    LOGINFO("AudioStatus received from the Audio Device and the timer is still active. So stopping the timer!\n");
                    m_audioStatusDetectionTimer.stop();
                }
                LOGINFO("AudioStatus received from the Audio Device. Updating the AudioStatus info! m_isAudioStatusInfoUpdated :%d, m_audioStatusReceived :%d, m_audioStatusTimerStarted:%d ", m_isAudioStatusInfoUpdated,m_audioStatusReceived,m_audioStatusTimerStarted);
            }
            LOGINFO("Command: ReportAudioStatus  %s audio Mute status %d  means %s  and current Volume level is %d \n",GetOpName(msg.opCode()),msg.status.getAudioMuteStatus(),msg.status.toString().c_str(),msg.status.getAudioVolume());
            std::list<Exchange::IHdmiCecSink::INotification*>::const_iterator index(_hdmiCecSinkNotifications.begin());
            while (index != _hdmiCecSinkNotifications.end()) {
                (*index)->ReportAudioStatusEvent(msg.status.getAudioMuteStatus(), msg.status.getAudioVolume());
                index++;
            }

         }
         void HdmiCecSinkImplementation::sendKeyPressEvent(const int logicalAddress, int keyCode)
         {
            if (!_instance) {
                return;
            }
            std::lock_guard<std::recursive_mutex> connectionLock(_instance->_connectionMutex);
            if(!(_instance->smConnection))
                return;

            LOGINFO(" sendKeyPressEvent logicalAddress 0x%x keycode 0x%x\n",logicalAddress,keyCode);
            _instance->smConnection->sendTo(LogicalAddress(logicalAddress), MessageEncoder().encode(UserControlPressed(static_cast<UICommand>(keyCode))), 100);
         }

         void HdmiCecSinkImplementation::sendUserControlPressed(const int logicalAddress, int keyCode)
        {
            if (!_instance) {
                return;
            }
            std::lock_guard<std::recursive_mutex> connectionLock(_instance->_connectionMutex);
            if(!(_instance->smConnection))
                return;

            LOGINFO(" sendUserControlPressed logicalAddress 0x%x keycode 0x%x\n",logicalAddress,keyCode);
            _instance->smConnection->sendTo(LogicalAddress(logicalAddress), MessageEncoder().encode(UserControlPressed(static_cast<UICommand>(keyCode))), 100);
        }

         void HdmiCecSinkImplementation::sendKeyReleaseEvent(const int logicalAddress)
         {
            if (!_instance) {
                return;
            }
            std::lock_guard<std::recursive_mutex> connectionLock(_instance->_connectionMutex);
            if(!(_instance->smConnection))
                return;
            
            LOGINFO(" sendKeyPressEvent logicalAddress 0x%x \n",logicalAddress);
            _instance->smConnection->sendTo(LogicalAddress(logicalAddress), MessageEncoder().encode(UserControlReleased()), 100);

         }

         void HdmiCecSinkImplementation::sendUserControlReleased(const int logicalAddress)
        {
            if (!_instance) {
                return;
            }
            std::lock_guard<std::recursive_mutex> connectionLock(_instance->_connectionMutex);
            if(!(_instance->smConnection))
                return;

            LOGINFO(" User Control Released \n");
            _instance->smConnection->sendTo(LogicalAddress(logicalAddress), MessageEncoder().encode(UserControlReleased()), 100);
        }

         void  HdmiCecSinkImplementation::sendDeviceUpdateInfo(const int logicalAddress)
         {
            LOGINFO("Send Device Update Info \n");
            std::list<Exchange::IHdmiCecSink::INotification*>::const_iterator index(_hdmiCecSinkNotifications.begin());
            while (index != _hdmiCecSinkNotifications.end()) {
                (*index)->OnDeviceInfoUpdated(logicalAddress);
                index++;
            }
        }
    void HdmiCecSinkImplementation::systemAudioModeRequest()
        {
            if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }
            std::lock_guard<std::recursive_mutex> connectionLock(_instance->_connectionMutex);
            if (cecEnableStatus != true) {
                LOGINFO("systemAudioModeRequest: Cec is disabled-> EnableCEC first");
                return;
            }
            if(!(_instance->smConnection))
            {
                return;
            }
            LOGINFO(" Send systemAudioModeRequest ");
            _instance->smConnection->sendTo(LogicalAddress::AUDIO_SYSTEM,MessageEncoder().encode(SystemAudioModeRequest(physical_addr)), 1000);

        }
         void HdmiCecSinkImplementation::sendGiveAudioStatusMsg()
        {
            if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }
            std::lock_guard<std::recursive_mutex> connectionLock(_instance->_connectionMutex);
            if(!(_instance->smConnection))
            {
                return;
            }
            LOGINFO(" Send GiveAudioStatus ");
            _instance->smConnection->sendTo(LogicalAddress::AUDIO_SYSTEM,MessageEncoder().encode(GiveAudioStatus()), 100);

        }
        void  HdmiCecSinkImplementation::reportAudioDevicePowerStatusInfo(const int logicalAddress, const int powerStatus)
        {
            JsonObject params;
            params["powerStatus"] = JsonValue(powerStatus);
            const int currentPowerState = powerState.load();
            LOGINFO("Panle power state is %s", currentPowerState ? "Off" : "On");
            if (powerStatus != AUDIO_DEVICE_POWERSTATE_OFF) {
                if (currentPowerState == DEVICE_POWER_STATE_ON ) {
                        LOGINFO("Notify DS!!! logicalAddress = %d , Audio device power status = %d \n", logicalAddress, powerStatus);
                        std::list<Exchange::IHdmiCecSink::INotification*>::const_iterator index(_hdmiCecSinkNotifications.begin());
                        while (index != _hdmiCecSinkNotifications.end()) {
                            (*index)->ReportAudioDevicePowerStatus(powerStatus);
                            index++;
                        }
            } else {
                LOGINFO("Not notifying audio device power state to DS");
            }
            } else {
                LOGINFO("Notify DS!!! logicalAddress = %d , Audio device power status = %d \n", logicalAddress, powerStatus);
                std::list<Exchange::IHdmiCecSink::INotification*>::const_iterator index(_hdmiCecSinkNotifications.begin());
                while (index != _hdmiCecSinkNotifications.end()) {
                    (*index)->ReportAudioDevicePowerStatus(powerStatus);
                    index++;
                }
            }
        }

        void HdmiCecSinkImplementation::SendStandbyMsgEvent(const int logicalAddress)
        {
            if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }
            std::list<Exchange::IHdmiCecSink::INotification*>::const_iterator index(_hdmiCecSinkNotifications.begin());
            while (index != _hdmiCecSinkNotifications.end()) {
                (*index)->StandbyMessageReceived(logicalAddress);
                index++;
            }
            
       }
       Core::hresult HdmiCecSinkImplementation::SetEnabled(const bool &enabled, HdmiCecSinkSuccess &successResult)
       {

            setEnabled(enabled);
            successResult.success = true;
            return Core::ERROR_NONE;
       }

       Core::hresult HdmiCecSinkImplementation::GetEnabled(bool &enabled, bool &success)
       {
            enabled = getEnabled();
            success = true;
            return Core::ERROR_NONE;
       }

       Core::hresult HdmiCecSinkImplementation::GetAudioDeviceConnectedStatus(bool &connected, bool &success)
       {
            connected = getAudioDeviceConnectedStatus();
            success = true;
            return Core::ERROR_NONE;
       }

      Core::hresult HdmiCecSinkImplementation::GetActiveSource(bool &available, uint8_t &logicalAddress, string &physicalAddress, string &deviceType, string &cecVersion, string &osdName, string &vendorID, string &powerStatus, string &port, bool &success)
       {
            char routeString[1024] = {'\0'};
            int length = 0;
            std::stringstream temp;

               if ( HdmiCecSinkImplementation::_instance->m_currentActiveSource != -1 )
            {
                int n = HdmiCecSinkImplementation::_instance->m_currentActiveSource;
                available = true;
                logicalAddress = HdmiCecSinkImplementation::_instance->deviceList[n].m_logicalAddress.toInt();
                physicalAddress = HdmiCecSinkImplementation::_instance->deviceList[n].m_physicalAddr.toString().c_str();
                deviceType = HdmiCecSinkImplementation::_instance->deviceList[n].m_deviceType.toString().c_str();
                cecVersion = HdmiCecSinkImplementation::_instance->deviceList[n].m_cecVersion.toString().c_str();
                osdName = HdmiCecSinkImplementation::_instance->deviceList[n].m_osdName.toString().c_str();
                vendorID = HdmiCecSinkImplementation::_instance->deviceList[n].m_vendorID.toString().c_str();
                powerStatus = HdmiCecSinkImplementation::_instance->deviceList[n].m_powerStatus.toString().c_str();

                if ( HdmiCecSinkImplementation::_instance->deviceList[n].m_physicalAddr.getByteValue(0) != 0 )
                {
                    snprintf(&routeString[length], sizeof(routeString) - length, "%s%d", "HDMI",(HdmiCecSinkImplementation::_instance->deviceList[n].m_physicalAddr.getByteValue(0) - 1));
                }
                else if ( HdmiCecSinkImplementation::_instance->deviceList[n].m_physicalAddr.getByteValue(0) == 0 )
                {
                    snprintf(&routeString[length], sizeof(routeString) - length, "%s", "TV");
                }

                temp << (char *)routeString;
                port = temp.str();

            }
            else
            {
                available = false;
            }

            success = true;
            return Core::ERROR_NONE;
            
       }

       Core::hresult HdmiCecSinkImplementation::GetDeviceList(uint32_t &numberofdevices, IHdmiCecSinkDeviceListIterator*& deviceList, bool &success)
       {

            numberofdevices = HdmiCecSinkImplementation::_instance->m_numberOfDevices;
            LOGINFO("getDeviceList  m_numberOfDevices :%d \n", HdmiCecSinkImplementation::_instance->m_numberOfDevices);
            std::vector<Exchange::IHdmiCecSink::HdmiCecSinkDevices> localDevices;
            Exchange::IHdmiCecSink::HdmiCecSinkDevices actual_hdmicecdevices = {0};

            for (int n = 0; n <= LogicalAddress::UNREGISTERED; n++)
            {

                if ( n != HdmiCecSinkImplementation::_instance->m_logicalAddressAllocated && 
                        HdmiCecSinkImplementation::_instance->deviceList[n].m_isDevicePresent )
                {

                    actual_hdmicecdevices.logicalAddress = HdmiCecSinkImplementation::_instance->deviceList[n].m_logicalAddress.toInt();
                    actual_hdmicecdevices.physicalAddress = HdmiCecSinkImplementation::_instance->deviceList[n].m_physicalAddr.toString().c_str();
                    actual_hdmicecdevices.deviceType = HdmiCecSinkImplementation::_instance->deviceList[n].m_deviceType.toString().c_str();
                    actual_hdmicecdevices.cecVersion = HdmiCecSinkImplementation::_instance->deviceList[n].m_cecVersion.toString().c_str();
                    actual_hdmicecdevices.osdName = HdmiCecSinkImplementation::_instance->deviceList[n].m_osdName.toString().c_str();
                    actual_hdmicecdevices.vendorID = HdmiCecSinkImplementation::_instance->deviceList[n].m_vendorID.toString().c_str();
                    actual_hdmicecdevices.powerStatus = HdmiCecSinkImplementation::_instance->deviceList[n].m_powerStatus.toString().c_str();
                    int hdmiPortNumber = -1;
                    LOGINFO("getDeviceList  m_numofHdmiInput:%d looking for Logical Address :%d \n", m_numofHdmiInput, HdmiCecSinkImplementation::_instance->deviceList[n].m_logicalAddress.toInt());
                    for (int i=0; i < m_numofHdmiInput; i++)
                    {
                         LOGINFO("getDeviceList  connected : %d, portid:%d LA: %d  \n", hdmiInputs[i].m_isConnected, hdmiInputs[i].m_portID, hdmiInputs[i].m_logicalAddr.toInt());
                         if(hdmiInputs[i].m_isConnected  && hdmiInputs[i].m_logicalAddr.toInt() == HdmiCecSinkImplementation::_instance->deviceList[n].m_logicalAddress.toInt())
                         {
                             hdmiPortNumber = hdmiInputs[i].m_portID;
                             LOGINFO("got portid :%d break \n", hdmiPortNumber);
                             break;
                         }
                    }
                    actual_hdmicecdevices.portNumber = std::to_string(hdmiPortNumber);
                    localDevices.push_back(actual_hdmicecdevices);
                }
            }

            deviceList = (Core::Service<RPC::IteratorType<Exchange::IHdmiCecSink::IHdmiCecSinkDeviceListIterator>>::Create<Exchange::IHdmiCecSink::IHdmiCecSinkDeviceListIterator>(localDevices));
            success = true;
            return Core::ERROR_NONE;
       }


       Core::hresult HdmiCecSinkImplementation::SetOSDName(const string &name, HdmiCecSinkSuccess &successResult)
       {

            LOGINFO("SetOSDName osdName: %s",name.c_str());
            osdName = name.c_str();
            Utils::persistJsonSettings (CEC_SETTING_ENABLED_FILE, CEC_SETTING_OSD_NAME, JsonValue(name.c_str()));

            successResult.success = true;
            return Core::ERROR_NONE;
        }

        Core::hresult HdmiCecSinkImplementation::GetOSDName(string &name, bool &success)
        {
            name = osdName.toString(); 
            LOGINFO("GetOSDName osdName : %s \n",osdName.toString().c_str());
            success = true;
            return Core::ERROR_NONE;
        }

        Core::hresult HdmiCecSinkImplementation::PrintDeviceList(bool &printed, bool &success)
        {
            printDeviceList();
            printed = true;
            success = true;
            return Core::ERROR_NONE;
        }

        Core::hresult HdmiCecSinkImplementation::SetActiveSource(HdmiCecSinkSuccess &successResult)
        {
            setActiveSource(false);
            successResult.success = true;
            return Core::ERROR_NONE;
        }

        Core::hresult HdmiCecSinkImplementation::SetActivePath(const string &activePath, HdmiCecSinkSuccess &successResult)
        {
            string activePathStr = activePath;
            PhysicalAddress phy_addr = PhysicalAddress(activePathStr);
            LOGINFO("Addr = %s, length = %zu", activePathStr.c_str(), activePathStr.length());
            setStreamPath(phy_addr);
            successResult.success = true;
            return Core::ERROR_NONE;
        }

        Core::hresult HdmiCecSinkImplementation::GetActiveRoute(bool &available, uint8_t &length, IHdmiCecSinkActivePathIterator*& pathList, string &ActiveRoute, bool &success)
        {
              std::vector<uint8_t> route;    
            char routeString[1024] = {'\0'};
            std::vector<Exchange::IHdmiCecSink::HdmiCecSinkActivePath> paths;
            std::stringstream temp;
            int stringLength = 0;

             if (HdmiCecSinkImplementation::_instance->m_currentActiveSource != -1 &&
                    HdmiCecSinkImplementation::_instance->m_currentActiveSource != HdmiCecSinkImplementation::_instance->m_logicalAddressAllocated )
            {
                   HdmiCecSinkImplementation::_instance->getActiveRoute(LogicalAddress(HdmiCecSinkImplementation::_instance->m_currentActiveSource), route);

                if (route.size())
                {
                    available = true;
                    length = route.size();

                    for (unsigned int i=0; i < route.size(); i++)
                    {
                        if ( route[i] != LogicalAddress::UNREGISTERED )
                        {
                            Exchange::IHdmiCecSink::HdmiCecSinkActivePath device;

                            device.logicalAddress = HdmiCecSinkImplementation::_instance->deviceList[route[i]].m_logicalAddress.toInt();
                            device.physicalAddress = HdmiCecSinkImplementation::_instance->deviceList[route[i]].m_physicalAddr.toString().c_str();
                            device.deviceType = HdmiCecSinkImplementation::_instance->deviceList[route[i]].m_deviceType.toString().c_str();
                            device.osdName = HdmiCecSinkImplementation::_instance->deviceList[route[i]].m_osdName.toString().c_str();
                            device.vendorID = HdmiCecSinkImplementation::_instance->deviceList[route[i]].m_vendorID.toString().c_str();

                            paths.emplace_back(std::move(device));

                            snprintf(&routeString[stringLength], sizeof(routeString) - stringLength, "%s", _instance->deviceList[route[i]].m_logicalAddress.toString().c_str());
                            stringLength += _instance->deviceList[route[i]].m_logicalAddress.toString().length();
                            snprintf(&routeString[stringLength], sizeof(routeString) - stringLength, "(%s", _instance->deviceList[route[i]].m_osdName.toString().c_str());
                            stringLength += _instance->deviceList[route[i]].m_osdName.toString().length();
                            snprintf(&routeString[stringLength], sizeof(routeString) - stringLength, "%s", ")-->");
                            stringLength += strlen(")-->");
                            if( i + 1 ==  route.size() )
                            {
                                snprintf(&routeString[stringLength], sizeof(routeString) - stringLength, "%s%d", "HDMI",(HdmiCecSinkImplementation::_instance->deviceList[route[i]].m_physicalAddr.getByteValue(0) - 1));
                            }
                        }
                    }

                    pathList = (Core::Service<RPC::IteratorType<Exchange::IHdmiCecSink::IHdmiCecSinkActivePathIterator>>::Create<Exchange::IHdmiCecSink::IHdmiCecSinkActivePathIterator>(paths));
                    temp << (char *)routeString;
                    ActiveRoute = temp.str(); 
                    LOGINFO("ActiveRoute = [%s]", routeString);
                }
                else{
                    available = false;
                }

            }
            else if ( HdmiCecSinkImplementation::_instance->m_currentActiveSource == HdmiCecSinkImplementation::_instance->m_logicalAddressAllocated )
            {
                available = true;
                ActiveRoute = "TV";
            }
            else
            {
                available = false;
            }

            success = true;
            return Core::ERROR_NONE;
        }

        Core::hresult HdmiCecSinkImplementation::RequestActiveSource(HdmiCecSinkSuccess &successResult)
        {
            requestActiveSource();
            successResult.success = true;
            return Core::ERROR_NONE;
        }

        Core::hresult HdmiCecSinkImplementation::SetRoutingChange(const string &oldPort, const string &newPort, HdmiCecSinkSuccess &successResult)
        {
            if ((oldPort.find("HDMI",0) != std::string::npos ||
                    oldPort.find("TV",0) != std::string::npos ) &&
                        (newPort.find("HDMI", 0) != std::string::npos ||
                        newPort.find("TV", 0) != std::string::npos ))
            {
                setRoutingChange(oldPort, newPort);
                successResult.success = true;
            }
            else
            {
                successResult.success = false;
            }
            return Core::ERROR_NONE;
       }

       Core::hresult HdmiCecSinkImplementation::SetMenuLanguage(const string &language, HdmiCecSinkSuccess &successResult) 
       {
        	std::string lang;

			lang = language;

			setCurrentLanguage(Language(lang.data()));
			sendMenuLanguage();
            successResult.success = true;

            return Core::ERROR_NONE;

        }


        Core::hresult HdmiCecSinkImplementation::SetVendorId(const string &vendorId, HdmiCecSinkSuccess &successResult)
        {

            unsigned int vendorID = 0x00;
            try
            {
                vendorID = stoi(vendorId,NULL,16);
            }
            catch (...)
            {
                LOGWARN("Exception in setVendorId set default value\n");
                vendorID = 0x0019FB;
            }
            appVendorId = {(uint8_t)(vendorID >> 16 & 0xff),(uint8_t)(vendorID>> 8 & 0xff),(uint8_t) (vendorID & 0xff)};
            LOGINFO("appVendorId : %s  vendorID :%x \n",appVendorId.toString().c_str(), vendorID );
            Utils::persistJsonSettings (CEC_SETTING_ENABLED_FILE, CEC_SETTING_VENDOR_ID, JsonValue(vendorID));

            successResult.success = true;
            return Core::ERROR_NONE;
        }
        Core::hresult HdmiCecSinkImplementation::SetupARCRouting(const bool &enabled, HdmiCecSinkSuccess &successResult)
       {
            if(enabled)
            {
                startArc();
            }
            else
            {
                stopArc();
            }

            successResult.success = true;
            return Core::ERROR_NONE;
       }

        Core::hresult HdmiCecSinkImplementation::GetVendorId(string &vendorid, bool &success)
        {
            LOGINFO("GetVendorId  appVendorId : %s  \n",appVendorId.toString().c_str());
            vendorid = appVendorId.toString() ;
            success = true;
            return Core::ERROR_NONE;
        }

        Core::hresult HdmiCecSinkImplementation::RequestShortAudioDescriptor(HdmiCecSinkSuccess &successResult)
        {
            requestShortaudioDescriptor();
            successResult.success = true;
            return Core::ERROR_NONE;
        }
        Core::hresult HdmiCecSinkImplementation::SendStandbyMessage(HdmiCecSinkSuccess &successResult)
        {
            sendStandbyMessage();
            successResult.success = true;
            return Core::ERROR_NONE;
        }

        Core::hresult HdmiCecSinkImplementation::SendAudioDevicePowerOnMessage(HdmiCecSinkSuccess &successResult)
        {
            LOGINFO("%s invoked. \n",__FUNCTION__);
            systemAudioModeRequest();
            successResult.success = true;
            return Core::ERROR_NONE;
        }
        Core::hresult HdmiCecSinkImplementation::SendKeyPressEvent(const uint32_t &logicalAddress, const uint32_t &keyCode, HdmiCecSinkSuccess &successResult)
        {
            SendKeyInfo keyInfo;

            keyInfo.logicalAddr = logicalAddress;
            keyInfo.keyCode     = keyCode;
            keyInfo.UserControl = "sendKeyPressEvent";
            std::unique_lock<std::mutex> lk(m_sendKeyEventMutex);
            m_SendKeyQueue.push(keyInfo);
                        m_sendKeyEventThreadRun = true;
            m_sendKeyCV.notify_one();
            LOGINFO("Post send key press event to queue size:%zu \n",m_SendKeyQueue.size());
            successResult.success = true;
            return Core::ERROR_NONE;
        }

        Core::hresult HdmiCecSinkImplementation::SendUserControlPressed(const uint32_t &logicalAddress, const uint32_t &keyCode, HdmiCecSinkSuccess &successResult)
        {

            SendKeyInfo keyInfo;
            keyInfo.logicalAddr = logicalAddress;
            keyInfo.keyCode     = keyCode;
            keyInfo.UserControl = "sendUserControlPressed";
            std::unique_lock<std::mutex> lk(m_sendKeyEventMutex);
            m_SendKeyQueue.push(keyInfo);
            m_sendKeyEventThreadRun = true;
            m_sendKeyCV.notify_one();
            LOGINFO("User control pressed, queue size:%zu \n",m_SendKeyQueue.size());
            successResult.success = true;
            return Core::ERROR_NONE;
        }

        Core::hresult HdmiCecSinkImplementation::SendUserControlReleased(const uint32_t &logicalAddress, HdmiCecSinkSuccess &successResult)
        {
            SendKeyInfo keyInfo;
            keyInfo.logicalAddr = logicalAddress;
            keyInfo.keyCode     = 0;
            keyInfo.UserControl = "sendUserControlReleased";
            std::unique_lock<std::mutex> lk(m_sendKeyEventMutex);
            m_SendKeyQueue.push(keyInfo);
            m_sendKeyEventThreadRun = true;
            m_sendKeyCV.notify_one();
            LOGINFO("User Control Released, queue size:%zu \n",m_SendKeyQueue.size());
            successResult.success = true;
            return Core::ERROR_NONE;
        }

       Core::hresult HdmiCecSinkImplementation::SendGetAudioStatusMessage(HdmiCecSinkSuccess &successResult)
        {
            sendGiveAudioStatusMsg();
            successResult.success = true;
            return Core::ERROR_NONE;
        }
       Core::hresult HdmiCecSinkImplementation::SetLatencyInfo(const string &videoLatency, const string &lowLatencyMode, const string &audioOutputCompensated, const string &audioOutputDelay, HdmiCecSinkSuccess &successResult)
        {
           int video_latency,audio_output_compensated,audio_output_delay;
           bool low_latency_mode;

           LOGINFO("SetLatencyInfo videoLatency : %s lowLatencyMode : %s audioOutputCompensated : %s audioOutputDelay : %s \n",videoLatency.c_str(),lowLatencyMode.c_str(),audioOutputCompensated.c_str(),audioOutputDelay.c_str());
           video_latency = stoi(videoLatency);
           low_latency_mode = stoi(lowLatencyMode);
           audio_output_compensated = stoi(audioOutputCompensated);
           audio_output_delay = stoi(audioOutputDelay);

           updateCurrentLatency(video_latency, low_latency_mode,audio_output_compensated, audio_output_delay);
           successResult.success = true;
           return Core::ERROR_NONE;
        }
        bool HdmiCecSinkImplementation::loadSettings()
        {
            Core::File file;
            file = CEC_SETTING_ENABLED_FILE;

            if( file.Open())
            {
                JsonObject parameters;
                parameters.IElement::FromFile(file);
                bool isConfigAdded = false;

                if( parameters.HasLabel(CEC_SETTING_ENABLED))
                {
                     getBoolParameter(CEC_SETTING_ENABLED, cecSettingEnabled);
                     LOGINFO("CEC_SETTING_ENABLED present value:%d",cecSettingEnabled);
                }
                else
                {
                    parameters[CEC_SETTING_ENABLED] = true;
                    cecSettingEnabled = true;
                    isConfigAdded = true;
                    LOGINFO("CEC_SETTING_ENABLED not present set dafult true:\n ");
                }

                if( parameters.HasLabel(CEC_SETTING_OTP_ENABLED))
                {
                    getBoolParameter(CEC_SETTING_OTP_ENABLED, cecOTPSettingEnabled);
                    LOGINFO("CEC_SETTING_OTP_ENABLED present value :%d",cecOTPSettingEnabled);
                }
                else
                {
                    parameters[CEC_SETTING_OTP_ENABLED] = true;
                    cecOTPSettingEnabled = true;
                    isConfigAdded = true;
                    LOGINFO("CEC_SETTING_OTP_ENABLED not present set dafult true:\n ");
                }
                if( parameters.HasLabel(CEC_SETTING_OSD_NAME))
                {
                    std::string osd_name;
                    getStringParameter(CEC_SETTING_OSD_NAME, osd_name);
                    osdName = osd_name.c_str();
                    LOGINFO("CEC_SETTING_OSD_NAME present osd_name :%s",osdName.toString().c_str());
                }
                else
                {
                    parameters[CEC_SETTING_OSD_NAME] = osdName.toString();
                    LOGINFO("CEC_SETTING_OSD_NMAE not  present set dafult value :%s\n ",osdName.toString().c_str());
                    isConfigAdded = true;
                }
                unsigned int  vendorId = (defaultVendorId.at(0) <<16) | ( defaultVendorId.at(1) << 8 ) | defaultVendorId.at(2);
                if( parameters.HasLabel(CEC_SETTING_VENDOR_ID))
                {
                    getNumberParameter(CEC_SETTING_VENDOR_ID, vendorId);
                    LOGINFO("CEC_SETTING_VENDOR_ID present :%x ",vendorId);
                }
                else
                {
                    LOGINFO("CEC_SETTING_VENDOR_ID not  present set dafult value :%x \n ",vendorId);
                    parameters[CEC_SETTING_VENDOR_ID] = vendorId;
                    isConfigAdded = true;
                }

                appVendorId = {(uint8_t)(vendorId >> 16 & 0xff),(uint8_t)(vendorId >> 8 & 0xff),(uint8_t) (vendorId & 0xff)}; 
                LOGINFO("appVendorId : %s  vendorId :%x \n",appVendorId.toString().c_str(), vendorId );

                if(isConfigAdded)
                {
                    LOGINFO("isConfigAdded true so update file:\n ");
                    file.Destroy();
                    file.Create();
                    parameters.IElement::ToFile(file);

                }

                file.Close();
            }
            else
            {
                LOGINFO("CEC_SETTING_ENABLED_FILE file not present create with default settings ");
                file.Open(false);
                if (!file.IsOpen())
                    file.Create();

                JsonObject parameters;
                unsigned int  vendorId = (defaultVendorId.at(0) <<16) | ( defaultVendorId.at(1) << 8 ) | defaultVendorId.at(2);
                parameters[CEC_SETTING_ENABLED] = true;
                parameters[CEC_SETTING_OSD_NAME] = osdName.toString();
                parameters[CEC_SETTING_VENDOR_ID] = vendorId;

                cecSettingEnabled = true;
                cecOTPSettingEnabled = true;
                parameters.IElement::ToFile(file);

                file.Close();

            }

            return cecSettingEnabled;
        }

       std::string HdmiCecSinkImplementation::mapToIso639_2(const string& lang_BCP47)
       {
               if (lang_BCP47.empty())
				   return "eng";
		   
               std::string lang = lang_BCP47.substr(0, lang_BCP47.find('-'));
               std::transform(lang.begin(), lang.end(), lang.begin(), ::tolower);

               if (lang.length() == 3)
				   return lang;

               static const std::unordered_map<std::string, std::string> iso639_1_to_2 = {
               {"en", "eng"},
               {"fr", "fra"},
               {"de", "deu"},
               {"es", "spa"},
               {"it", "ita"},
               {"pt", "por"},
               {"ru", "rus"},
               {"zh", "zho"},
               {"ja", "jpn"},
               {"ko", "kor"},
               {"ar", "ara"},
               {"hi", "hin"},
               {"nl", "nld"},
               {"sv", "swe"},
               {"fi", "fin"},
               {"no", "nor"},
               {"da", "dan"},
               {"pl", "pol"},
               {"tr", "tur"}
               };

               auto it = iso639_1_to_2.find(lang);
               if (it != iso639_1_to_2.end())
                       return it->second;

               return "eng";
       }

        void HdmiCecSinkImplementation::setEnabled(bool enabled)
        {
           LOGINFO("Entered setEnabled: %d  cecSettingEnabled :%d ",enabled, cecSettingEnabled);

           if (cecSettingEnabled != enabled)
           {
               Utils::persistJsonSettings (CEC_SETTING_ENABLED_FILE, CEC_SETTING_ENABLED, JsonValue(enabled));
               cecSettingEnabled = enabled;
           }
           if(true == enabled)
           {
               CECEnable();
           }
           else
           {
               invalidateWakeSession();
               CECDisable();
           }
           return;
        }

        void HdmiCecSinkImplementation::updateImageViewOn(const int logicalAddress)
        {
            if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }

            if ( _instance->m_logicalAddressAllocated == LogicalAddress::UNREGISTERED ||
                    logicalAddress == LogicalAddress::UNREGISTERED ){
                LOGERR("Logical Address NOT Allocated");
                return;
            }

            const auto wakeEligibility = _instance->getWakeEligibility(logicalAddress);
            _instance->queueWakeupFromStandby(logicalAddress, wakeEligibility);
            _instance->notifyImageViewOn(logicalAddress);
        }

        void HdmiCecSinkImplementation::notifyImageViewOn(const int logicalAddress)
        {
            auto snapshot = snapshotNotifications();
            for (auto* subscriber : snapshot.subscribers) {
                subscriber->OnImageViewOnMsg(logicalAddress);
            }
        }

        void HdmiCecSinkImplementation::updateTextViewOn(const int logicalAddress)
        {
            JsonObject params;
            if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }

            if ( _instance->m_logicalAddressAllocated == LogicalAddress::UNREGISTERED ||
                    logicalAddress == LogicalAddress::UNREGISTERED ){
                LOGERR("Logical Address NOT Allocated");
                return;
            }

            const auto wakeEligibility = _instance->getWakeEligibility(logicalAddress);
            _instance->queueWakeupFromStandby(logicalAddress, wakeEligibility);
            _instance->notifyTextViewOn(logicalAddress);
        }

        void HdmiCecSinkImplementation::notifyTextViewOn(const int logicalAddress)
        {
            auto snapshot = snapshotNotifications();
            for (auto* subscriber : snapshot.subscribers) {
                subscriber->OnTextViewOnMsg(logicalAddress);
            }
        }

        bool HdmiCecSinkImplementation::notifyWakeupFromStandby(const DeferredWakeNotification& notification)
        {
            if (!confirmWakePowerState(notification)) {
                return false;
            }
            auto& delivery = *notification.delivery;
            if (!delivery.recipientsSelected) {
                auto snapshot = snapshotNotifications();
                std::lock_guard<std::mutex> lock(_deferredWakeNotificationMutex);
                if (!canDispatchWakeLocked(notification)) {
                    return false;
                }
                delivery.snapshot = std::move(snapshot);
                delivery.recipientsSelected = true;
            }

            while (true) {
                Exchange::IHdmiCecSink::INotification* subscriber = nullptr;
                {
                    std::lock_guard<std::mutex> lock(_deferredWakeNotificationMutex);
                    if (!canDispatchWakeLocked(notification)) {
                        return false;
                    }
                    delivery.started = true;
                    if (delivery.nextSubscriber >= delivery.snapshot.subscribers.size()) {
                        return true;
                    }
                    subscriber = delivery.snapshot.subscribers[delivery.nextSubscriber];
                }

                auto registration = beginNotificationCallback(subscriber);
                if (!registration) {
                    std::lock_guard<std::mutex> lock(_deferredWakeNotificationMutex);
                    if (!isWakeRequestCurrentLocked(notification)) {
                        return false;
                    }
                    ++delivery.nextSubscriber;
                    continue;
                }

                struct NotificationCallbackGuard {
                    HdmiCecSinkImplementation& owner;
                    std::shared_ptr<NotificationRegistration> registration;
                    ~NotificationCallbackGuard()
                    {
                        owner.finishNotificationCallback(registration);
                    }
                } callbackGuard{*this, registration};

                {
                    std::lock_guard<std::mutex> lock(_deferredWakeNotificationMutex);
                    if (!canDispatchWakeLocked(notification)) {
                        return false;
                    }
                }
                subscriber->OnWakeupFromStandby(notification.logicalAddress);
                {
                    std::lock_guard<std::mutex> lock(_deferredWakeNotificationMutex);
                    ++delivery.nextSubscriber;
                }
            }
        }

        void HdmiCecSinkImplementation::updateDeviceChain(const LogicalAddress &logicalAddress, const PhysicalAddress &phy_addr)
        {
            if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }

            if ( _instance->m_logicalAddressAllocated == LogicalAddress::UNREGISTERED){
                LOGERR("Logical Address NOT Allocated");
                return;
            }

            if (_instance->deviceList[logicalAddress.toInt()].m_isDevicePresent &&
                    logicalAddress.toInt() != _instance->m_logicalAddressAllocated)
            {
                for (int i=0; i < m_numofHdmiInput; i++) 
                {
                    LOGINFO(" addr = %d, portID = %d", phy_addr.getByteValue(0), hdmiInputs[i].m_portID);
                    if (phy_addr.getByteValue(0) == (hdmiInputs[i].m_portID + 1)) {
                        hdmiInputs[i].addChild(logicalAddress, phy_addr);
                    }
                }
            }
        }

        void HdmiCecSinkImplementation::getActiveRoute(const LogicalAddress &logicalAddress, std::vector<uint8_t> &route)
        {
            if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }

            if ( _instance->m_logicalAddressAllocated == LogicalAddress::UNREGISTERED ||
                    logicalAddress.toInt() == LogicalAddress::UNREGISTERED ){
                LOGERR("Logical Address NOT Allocated");
                return;
            }

            if (_instance->deviceList[logicalAddress.toInt()].m_isDevicePresent &&
                    logicalAddress.toInt() != _instance->m_logicalAddressAllocated &&
                        _instance->deviceList[logicalAddress.toInt()].m_isActiveSource )
            {
                route.clear();
                for (int i=0; i < m_numofHdmiInput; i++) 
                {
                    LOGINFO("physicalAddress = [%d], portID = %d", _instance->deviceList[logicalAddress.toInt()].m_physicalAddr.getByteValue(0), hdmiInputs[i].m_portID);
                    if (_instance->deviceList[logicalAddress.toInt()].m_physicalAddr.getByteValue(0) == (hdmiInputs[i].m_portID + 1)) {
                        hdmiInputs[i].getRoute(_instance->deviceList[logicalAddress.toInt()].m_physicalAddr, route);
                    }
                }
            }
            else {
                LOGERR("Not in correct state to Find Route");
            }
        }


        void HdmiCecSinkImplementation::CheckHdmiInState()
        {
            bool isAnyPortConnected = false;

            for( int i = 0; i < m_numofHdmiInput; i++ )
            {
                bool isConnected = false;


                try
                {
                    LOGINFO("update Port Status [%d] \n", i);
                    isConnected = device::HdmiInput::getInstance().isPortConnected(i);
                }
                catch (const device::Exception& err)
                {
                    LOGWARN("HdmiInput::isPortConnected failed for port %d", i);
                    LOG_DEVICE_EXCEPTION0();
                    isConnected = false;
                }
                catch (const std::exception& e)
                {
                    LOGWARN("std::exception while checking HDMI port %d connection state: %s", i, e.what());
                    isConnected = false;
                }

                hdmiInputs[i].update(isConnected);

                LOGINFO("Is HDMI In Port [%d] connected [%d] \n",i, hdmiInputs[i].m_isConnected);
				if (i == 0 && hdmiInputs[i].m_isConnected == 1) {
             		t2_event_d("HDMI_INFO_PORT1connected", 1);
				}
				else if (i == 1 && hdmiInputs[i].m_isConnected == 1) {
             		t2_event_d("HDMI_INFO_PORT2connected", 1);
				}
				else if (i == 2 && hdmiInputs[i].m_isConnected == 1) {
             		t2_event_d("HDMI_INFO_PORT3connected", 1);
				}
				
                if ( hdmiInputs[i].m_isConnected )
                {
                    isAnyPortConnected = true;
                }
            }

            if ( isAnyPortConnected ) {
                m_isHdmiInConnected = true;
            } else {
                m_isHdmiInConnected = false;
            }
        }

        void HdmiCecSinkImplementation::requestActiveSource()
        {
            if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }

            std::lock_guard<std::recursive_mutex> connectionLock(_instance->_connectionMutex);
            if(!(_instance->smConnection))
            {
                return;
            }
            if ( _instance->m_logicalAddressAllocated == LogicalAddress::UNREGISTERED ){
                LOGERR("Logical Address NOT Allocated");
                return;
            }


            _instance->smConnection->sendTo(LogicalAddress::BROADCAST, 
                                        MessageEncoder().encode(CCECRequestActiveSource()), 500);
        }

        void HdmiCecSinkImplementation::setActiveSource(bool isResponse)
        {
            if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }

                        std::lock_guard<std::recursive_mutex> connectionLock(_instance->_connectionMutex);
                        if(!(_instance->smConnection))
            {
                return;
            }
            if ( _instance->m_logicalAddressAllocated == LogicalAddress::UNREGISTERED ){
                LOGERR("Logical Address NOT Allocated");
                return;
            }

            if (isResponse && (_instance->m_currentActiveSource != _instance->m_logicalAddressAllocated) )
            {
                LOGWARN("TV is not current Active Source");
                return;
            }

            _instance->smConnection->sendTo(LogicalAddress::BROADCAST, 
                                        MessageEncoder().encode(ActiveSource(_instance->deviceList[_instance->m_logicalAddressAllocated].m_physicalAddr)), 500);
            _instance->m_currentActiveSource = _instance->m_logicalAddressAllocated;
        }

        void HdmiCecSinkImplementation::setCurrentLanguage(const Language &lang)
        {
            if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }

            if ( _instance->m_logicalAddressAllocated == LogicalAddress::UNREGISTERED ){
                LOGERR("Logical Address NOT Allocated");
                return;
            }

            _instance->deviceList[_instance->m_logicalAddressAllocated].m_currentLanguage = lang;
        }

        void HdmiCecSinkImplementation::sendMenuLanguage()
        {
            Language lang = "";
            if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }

                        std::lock_guard<std::recursive_mutex> connectionLock(_instance->_connectionMutex);
                        if(!(_instance->smConnection))
            {
                return;
            }
            if ( _instance->m_logicalAddressAllocated == LogicalAddress::UNREGISTERED ){
                LOGERR("Logical Address NOT Allocated");
                return;
            }

            lang = _instance->deviceList[_instance->m_logicalAddressAllocated].m_currentLanguage;

            _instance->smConnection->sendTo(LogicalAddress::BROADCAST, MessageEncoder().encode(CCECSetMenuLanguage(lang)), 100);
        }

        void HdmiCecSinkImplementation::updateInActiveSource(const int logical_address, const InActiveSource &source )
        {
            JsonObject params;
            if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }

            if ( _instance->m_logicalAddressAllocated == LogicalAddress::UNREGISTERED ){
                LOGERR("Logical Address NOT Allocated");
                return;
            }

            if( logical_address != _instance->m_logicalAddressAllocated )
            {
                _instance->deviceList[logical_address].m_isActiveSource = false;

                if ( _instance->m_currentActiveSource == logical_address )
                {
                    _instance->m_currentActiveSource = -1;
                }
                std::list<Exchange::IHdmiCecSink::INotification*>::const_iterator index(_hdmiCecSinkNotifications.begin());
                while (index != _hdmiCecSinkNotifications.end()) {
                    (*index)->OnInActiveSource(logical_address, source.physicalAddress.toString());
                    index++;
                }
            }
        }

    void HdmiCecSinkImplementation::updateActiveSource(const int logical_address, const ActiveSource &source )
           {
               JsonObject params;
            if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }

            if ( _instance->m_logicalAddressAllocated == LogicalAddress::UNREGISTERED ){
                LOGERR("Logical Address NOT Allocated");
                return;
            }

            if( logical_address != _instance->m_logicalAddressAllocated )
            {
                // Device-list bookkeeping always runs synchronously, in message order.
                if ( _instance->m_currentActiveSource != -1 )
                {
                    _instance->deviceList[_instance->m_currentActiveSource].m_isActiveSource = false;
                }

                _instance->deviceList[logical_address].m_isActiveSource = true;
                _instance->deviceList[logical_address].update(source.physicalAddress);
                _instance->m_currentActiveSource = logical_address;

                const auto wakeEligibility = _instance->getWakeEligibility(logical_address);
                _instance->queueWakeupFromStandby(logical_address, wakeEligibility);
                _instance->notifyActiveSource(logical_address, source.physicalAddress.toString().c_str());
            }
           }

           void HdmiCecSinkImplementation::notifyActiveSource(const int logical_address, const string& physicalAddress)
           {
                auto snapshot = snapshotNotifications();
                for (auto* subscriber : snapshot.subscribers) {
                    subscriber->OnActiveSourceChange(logical_address, physicalAddress);
                }
           }

                void HdmiCecSinkImplementation::requestShortaudioDescriptor()
            {
                if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }

                        std::lock_guard<std::recursive_mutex> connectionLock(_instance->_connectionMutex);
                        if (cecEnableStatus != true) {
                            LOGINFO("requestShortaudioDescriptor: cec is disabled-> EnableCEC first");
                            return;
                        }
                        if(!(_instance->smConnection))
            {
                return;
            }
            if ( _instance->m_logicalAddressAllocated == LogicalAddress::UNREGISTERED ){
                LOGERR("Logical Address NOT Allocated");
                return;
            }

                        LOGINFO(" Send requestShortAudioDescriptor Message ");
                    _instance->smConnection->sendTo(LogicalAddress::AUDIO_SYSTEM,MessageEncoder().encode(CCECRequestShortAudioDescriptor(formatid,audioFormatCode,numberofdescriptor)), 1000);

        }

        Core::hresult HdmiCecSinkImplementation::RequestAudioDevicePowerStatus(HdmiCecSinkSuccess &successResult)
        {
            if(!HdmiCecSinkImplementation::_instance)
            {
                LOGWARN("[%s]HdmiCecSinkImplementation instance is NULL", __FUNCTION__);
                successResult.success = false;
                return  Core::ERROR_GENERAL;
            }
            std::lock_guard<std::recursive_mutex> connectionLock(_instance->_connectionMutex);
            if (cecEnableStatus != true) {
                LOGWARN("[%s]cec is disabled-> EnableCEC first", __FUNCTION__);
                successResult.success = false;
                return Core::ERROR_GENERAL;
            }
            if(!(_instance->smConnection))
            {
                LOGWARN("[%s]smConnection is NULL", __FUNCTION__);
                successResult.success = false;
                return  Core::ERROR_GENERAL;
            }
            if ( _instance->m_logicalAddressAllocated == LogicalAddress::UNREGISTERED ){
                LOGWARN("[%s]Logical Address NOT Allocated", __FUNCTION__);
                successResult.success = false;
                return  Core::ERROR_GENERAL;
            }
            LOGINFO(" Send GiveDevicePowerStatus Message to Audio system in the network \n");
            _instance->smConnection->sendTo(LogicalAddress::AUDIO_SYSTEM, MessageEncoder().encode(GiveDevicePowerStatus()), 500);
            m_audioDevicePowerStatusRequested = true;
            successResult.success = true;
            return Core::ERROR_NONE;
        }

        void HdmiCecSinkImplementation::sendFeatureAbort(const LogicalAddress logicalAddress, const OpCode feature, const AbortReason reason)
            {

                       if(!HdmiCecSinkImplementation::_instance)
                               return;
                       std::lock_guard<std::recursive_mutex> connectionLock(_instance->_connectionMutex);
                       if(!(_instance->smConnection))
                           return;
               LOGINFO(" Sending FeatureAbort to %s for opcode %s with reason %s ",logicalAddress.toString().c_str(),feature.toString().c_str(),reason.toString().c_str());
                       _instance->smConnection->sendTo(logicalAddress, MessageEncoder().encode(FeatureAbort(feature,reason)), 500);
                 }

               void HdmiCecSinkImplementation::reportFeatureAbortEvent(const LogicalAddress logicalAddress, const OpCode featureOpcode, const AbortReason abortReason)
               {
                        LOGINFO(" Notifying the UI FeatureAbort from the %s for the opcode %s with the reason %s ",logicalAddress.toString().c_str(),featureOpcode.toString().c_str(),abortReason.toString().c_str());
                        std::list<Exchange::IHdmiCecSink::INotification*>::const_iterator index(_hdmiCecSinkNotifications.begin());
                        while (index != _hdmiCecSinkNotifications.end()) {
                            (*index)->ReportFeatureAbortEvent(logicalAddress.toInt(), featureOpcode.opCode(), abortReason.toInt());
                            index++;
                        }
               }

    void HdmiCecSinkImplementation::pingDevices(std::vector<int> &connected , std::vector<int> &disconnected)
        {
            int i;

        if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }
                if(!(_instance->smConnection))
                    return;

            if ( _instance->m_logicalAddressAllocated == LogicalAddress::UNREGISTERED ){
                LOGERR("Logical Address NOT Allocated");
                return;
            }

            for(i=0; i< LogicalAddress::UNREGISTERED; i++ ) {
                if ( i != _instance->m_logicalAddressAllocated )
                {
                    //LOGWARN("PING for  0x%x \r\n",i);
                    try {
                        std::lock_guard<std::recursive_mutex> connectionLock(_instance->_connectionMutex);
                        _instance->smConnection->ping(LogicalAddress(_instance->m_logicalAddressAllocated), LogicalAddress(i), Throw_e());
                    }
                    catch(CECNoAckException &e)
                    {
                        if ( _instance->deviceList[i].m_isDevicePresent ) {
                            try {
                                disconnected.push_back(i);
                            } catch (const std::bad_alloc& e) {
                                LOGERR("Memory allocation failed in disconnected vector: %s", e.what());
                            }
                        }
                                                //LOGWARN("Ping device: 0x%x caught %s \r\n", i, e.what());
                        usleep(50000);
                        continue;
                    }
                      catch(Exception &e)
                      {
                        LOGWARN("Ping device: 0x%x caught %s \r\n", i, e.what());
                                                usleep(50000);
                                                continue;
                      }

                      /* If we get ACK, then the device is present in the network*/
                      if ( !_instance->deviceList[i].m_isDevicePresent )
                      {
                          try {
                              connected.push_back(i);
                          } catch (const std::bad_alloc& e) {
                              LOGERR("Memory allocation failed in connected vector: %s", e.what());
                          }
                                                //LOGWARN("Ping success, added device: 0x%x \r\n", i);
                      }
                      usleep(50000);      
                }
               }
        }

        int HdmiCecSinkImplementation::requestType( const int logicalAddress ) {
            int requestType = CECDeviceParams::REQUEST_NONE;

            if ( !_instance->deviceList[logicalAddress].m_isPAUpdated || !_instance->deviceList[logicalAddress].m_isDeviceTypeUpdated ) {
                requestType = CECDeviceParams::REQUEST_PHISICAL_ADDRESS;     
            }else if ( !_instance->deviceList[logicalAddress].m_isOSDNameUpdated ) {
                requestType = CECDeviceParams::REQUEST_OSD_NAME;
            }else if ( !_instance->deviceList[logicalAddress].m_isVersionUpdated ) {
                requestType = CECDeviceParams::REQUEST_CEC_VERSION;
            }else if ( !_instance->deviceList[logicalAddress].m_isVendorIDUpdated ) {
                requestType = CECDeviceParams::REQUEST_DEVICE_VENDOR_ID;
            }else if ( !_instance->deviceList[logicalAddress].m_isPowerStatusUpdated ) {
                requestType = CECDeviceParams::REQUEST_POWER_STATUS;
            }

            return requestType;
        }

        void HdmiCecSinkImplementation::printDeviceList() {
            int i;

            if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }

            for(i=0; i< 16; i++)
            {
                if (HdmiCecSinkImplementation::_instance->deviceList[i].m_isDevicePresent) {
                LOGINFO("------ Device ID = %d--------", i);
                HdmiCecSinkImplementation::_instance->deviceList[i].printVariable();
                LOGINFO("-----------------------------");
                }
            }
        }

        void HdmiCecSinkImplementation::setStreamPath( const PhysicalAddress &physical_addr) {

            if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }

            std::lock_guard<std::recursive_mutex> connectionLock(_instance->_connectionMutex);
                        if(!(_instance->smConnection))
            {
                return;
            }
            if ( _instance->m_logicalAddressAllocated == LogicalAddress::UNREGISTERED){
                LOGERR("Logical Address NOT Allocated Or its not valid");
                return;
            }

            _instance->smConnection->sendTo(LogicalAddress(LogicalAddress::BROADCAST), MessageEncoder().encode(SetStreamPath(physical_addr)), 500);
        }

        void HdmiCecSinkImplementation::setRoutingChange(const std::string &from, const std::string &to) {
            PhysicalAddress oldPhyAddr = {0xF,0xF,0xF,0xF};
            PhysicalAddress newPhyAddr = {0xF,0xF,0xF,0xF};
            int oldPortID = -1;
            int newPortID = -1;

            if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }

            std::lock_guard<std::recursive_mutex> connectionLock(_instance->_connectionMutex);
            if ( _instance->m_logicalAddressAllocated == LogicalAddress::UNREGISTERED){
                LOGERR("Logical Address NOT Allocated Or its not valid");
                return;
            }

            if( from.find("TV",0) != std::string::npos )
            {
                oldPhyAddr = _instance->deviceList[_instance->m_logicalAddressAllocated].m_physicalAddr;                
                _instance->m_currentActiveSource = -1;
            }
            else
            {
                oldPortID = stoi(from.substr(4,1),NULL,16);
                if ( oldPortID < _instance->m_numofHdmiInput )
                {
                    oldPhyAddr = _instance->hdmiInputs[oldPortID].m_physicalAddr;
                }
                else
                {
                    LOGERR("Invalid HDMI Old Port ID");
                    return;
                }
            }

            if( to.find("TV",0) != std::string::npos )
            {
                newPhyAddr = _instance->deviceList[_instance->m_logicalAddressAllocated].m_physicalAddr;
                /*set active source as TV */
                _instance->m_currentActiveSource = _instance->m_logicalAddressAllocated;
            }
            else
            {
                newPortID = stoi(to.substr(4,1),NULL,16);

                if ( newPortID < _instance->m_numofHdmiInput )
                {
                    newPhyAddr = _instance->hdmiInputs[newPortID].m_physicalAddr;
                }
                else
                {
                    LOGERR("Invalid HDMI New Port ID");
                    return;
                }
            }

                        if(!(_instance->smConnection))
            {
                return;
            }
            _instance->smConnection->sendTo(LogicalAddress(LogicalAddress::BROADCAST), MessageEncoder().encode(RoutingChange(oldPhyAddr, newPhyAddr)), 500);
        }

        void HdmiCecSinkImplementation::addDevice(const int logicalAddress) {
            JsonObject params;

            if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }

            if ( _instance->m_logicalAddressAllocated == LogicalAddress::UNREGISTERED){
                LOGERR("Logical Address NOT Allocated");
                return;
            }

            if ( !HdmiCecSinkImplementation::_instance->deviceList[logicalAddress].m_isDevicePresent )
             {
                 HdmiCecSinkImplementation::_instance->deviceList[logicalAddress].m_isDevicePresent = true;
                HdmiCecSinkImplementation::_instance->deviceList[logicalAddress].m_logicalAddress = LogicalAddress(logicalAddress);
                HdmiCecSinkImplementation::_instance->m_numberOfDevices++;
                HdmiCecSinkImplementation::_instance->m_pollNextState = POLL_THREAD_STATE_INFO;

                if(logicalAddress == 0x5)
                {
                    LOGINFO(" logicalAddress =%d , Audio device detected, Notify Device Settings", logicalAddress );
                    hdmiCecAudioDeviceConnected = true;
                    std::list<Exchange::IHdmiCecSink::INotification*>::const_iterator index(_hdmiCecSinkNotifications.begin());
                    while (index != _hdmiCecSinkNotifications.end()) {
                        (*index)->ReportAudioDeviceConnectedStatus("success", "true");
                        index++;
                    }
                }
                std::list<Exchange::IHdmiCecSink::INotification*>::const_iterator index(_hdmiCecSinkNotifications.begin());
                while (index != _hdmiCecSinkNotifications.end()) {
                    (*index)->OnDeviceAdded(logicalAddress);
                    index++;
                }
             }
        }

        void HdmiCecSinkImplementation::removeDevice(const int logicalAddress) {
            JsonObject params;

            if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }

            if ( _instance->m_logicalAddressAllocated == LogicalAddress::UNREGISTERED){
                LOGERR("Logical Address NOT Allocated");
                return;
            }

            if (_instance->deviceList[logicalAddress].m_isDevicePresent)
            {
                _instance->m_numberOfDevices--;

                for (int i=0; i < m_numofHdmiInput; i++) 
                {
                    if (_instance->deviceList[logicalAddress].m_physicalAddr.getByteValue(0) == (hdmiInputs[i].m_portID + 1)) {
                        hdmiInputs[i].removeChild(_instance->deviceList[logicalAddress].m_physicalAddr);
                                                hdmiInputs[i].update(LogicalAddress(LogicalAddress::UNREGISTERED));
                    }
                }

                if(logicalAddress == 0x5)
                {
                    LOGINFO(" logicalAddress =%d , Audio device removed, Notify Device Settings", logicalAddress );

                    hdmiCecAudioDeviceConnected = false;
                    if (m_audioStatusDetectionTimer.isActive()){
                        m_audioStatusDetectionTimer.stop();
                    }
                    m_isAudioStatusInfoUpdated = false;
                    m_audioStatusReceived = false;
                    m_audioStatusTimerStarted = false;
                    LOGINFO("Audio device removed, reset the audio status info.  m_isAudioStatusInfoUpdated :%d, m_audioStatusReceived :%d, m_audioStatusTimerStarted:%d ", m_isAudioStatusInfoUpdated,m_audioStatusReceived,m_audioStatusTimerStarted);
                    std::list<Exchange::IHdmiCecSink::INotification*>::const_iterator index(_hdmiCecSinkNotifications.begin());
                    while (index != _hdmiCecSinkNotifications.end()) {
                        (*index)->ReportAudioDeviceConnectedStatus("success", "false");
                        index++;
                    }
                }

                _instance->deviceList[logicalAddress].m_isRequestRetry = 0;
                _instance->deviceList[logicalAddress].clear();
                std::list<Exchange::IHdmiCecSink::INotification*>::const_iterator index(_hdmiCecSinkNotifications.begin());
                while (index != _hdmiCecSinkNotifications.end()) {
                    (*index)->OnDeviceRemoved(logicalAddress);
                    index++;
                }
            }
        }

        void HdmiCecSinkImplementation::request(const int logicalAddress) {
            int requestType;

            if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }
                        std::lock_guard<std::recursive_mutex> connectionLock(_instance->_connectionMutex);
                        if(!(_instance->smConnection))
            {
                return;
            }
            if ( _instance->m_logicalAddressAllocated == LogicalAddress::UNREGISTERED || logicalAddress >= LogicalAddress::UNREGISTERED + TEST_ADD ){
                LOGERR("Logical Address NOT Allocated Or its not valid");
                return;
            }

            requestType = _instance->requestType(logicalAddress);
            _instance->deviceList[logicalAddress].m_isRequested = requestType;

            switch (requestType)
            {
                case CECDeviceParams::REQUEST_PHISICAL_ADDRESS :
                {
                    _instance->smConnection->sendTo(LogicalAddress(logicalAddress), MessageEncoder().encode(GivePhysicalAddress()), 200);
                }
                    break;

                case CECDeviceParams::REQUEST_CEC_VERSION :
                {
                    _instance->smConnection->sendTo(LogicalAddress(logicalAddress), MessageEncoder().encode(GetCECVersion()), 100);
                }
                    break;

                case CECDeviceParams::REQUEST_DEVICE_VENDOR_ID :
                {
                    _instance->smConnection->sendTo(LogicalAddress(logicalAddress), MessageEncoder().encode(GiveDeviceVendorID()), 100);
                }
                    break;

                case CECDeviceParams::REQUEST_OSD_NAME :    
                {
                    _instance->smConnection->sendTo(LogicalAddress(logicalAddress), MessageEncoder().encode(GiveOSDName()), 500);
                }
                    break;

                case CECDeviceParams::REQUEST_POWER_STATUS :    
                {
                    _instance->smConnection->sendTo(LogicalAddress(logicalAddress), MessageEncoder().encode(GiveDevicePowerStatus()), 100);
                }
                    break;
                default:
                {
                    _instance->deviceList[logicalAddress].m_isRequested = CECDeviceParams::REQUEST_NONE;
                }
                    break;
            }

            _instance->deviceList[logicalAddress].m_requestTime = std::chrono::steady_clock::now();
        }

        int HdmiCecSinkImplementation::requestStatus(const int logicalAddress) {
            std::chrono::duration<double,std::milli> elapsed;
            bool isElapsed = false;

            if(!HdmiCecSinkImplementation::_instance)
                return -1;


            if ( _instance->m_logicalAddressAllocated == LogicalAddress::UNREGISTERED || logicalAddress >= LogicalAddress::UNREGISTERED + TEST_ADD ) {
                LOGERR("Logical Address NOT Allocated Or its not valid");
                return -1;
            }

            switch ( _instance->deviceList[logicalAddress].m_isRequested ) {
                case CECDeviceParams::REQUEST_PHISICAL_ADDRESS :
                {
                    if( _instance->deviceList[logicalAddress].m_isPAUpdated &&
                            _instance->deviceList[logicalAddress].m_isDeviceTypeUpdated )
                    {
                        _instance->deviceList[logicalAddress].m_isRequested = CECDeviceParams::REQUEST_NONE;
                    }
                }
                    break;

                case CECDeviceParams::REQUEST_CEC_VERSION :
                {
                    if( _instance->deviceList[logicalAddress].m_isVersionUpdated )
                    {
                        _instance->deviceList[logicalAddress].m_isRequested = CECDeviceParams::REQUEST_NONE;
                    }
                }
                    break;

                case CECDeviceParams::REQUEST_DEVICE_VENDOR_ID :
                {
                    if( _instance->deviceList[logicalAddress].m_isVendorIDUpdated )
                    {
                        _instance->deviceList[logicalAddress].m_isRequested = CECDeviceParams::REQUEST_NONE;
                    }
                }
                    break;

                case CECDeviceParams::REQUEST_OSD_NAME :    
                {
                    if( _instance->deviceList[logicalAddress].m_isOSDNameUpdated )
                    {
                        _instance->deviceList[logicalAddress].m_isRequested = CECDeviceParams::REQUEST_NONE;
                    }
                }
                    break;

                case CECDeviceParams::REQUEST_POWER_STATUS :    
                {
                    if( _instance->deviceList[logicalAddress].m_isPowerStatusUpdated )
                    {
                        _instance->deviceList[logicalAddress].m_isRequested = CECDeviceParams::REQUEST_NONE;
                    }
                }
                    break;
                default:
                    break;    
            }

            if ( _instance->deviceList[logicalAddress].m_isRequested != CECDeviceParams::REQUEST_NONE )
            {
                elapsed = std::chrono::steady_clock::now() - _instance->deviceList[logicalAddress].m_requestTime;

                if ( elapsed.count() > HDMICECSINK_REQUEST_MAX_WAIT_TIME_MS )
                {
                    LOGINFO("request elapsed ");
                    isElapsed = true;    
                }
            }

            if (isElapsed)
            {
                /* For some request it should be retry, like report physical address etc for other we can have default values */
                switch( _instance->deviceList[logicalAddress].m_isRequested )
                {
                    case CECDeviceParams::REQUEST_PHISICAL_ADDRESS :
                    {
                        LOGINFO("Retry for REQUEST_PHISICAL_ADDRESS = %d", _instance->deviceList[logicalAddress].m_isRequestRetry);
                        /* Update with Invalid Physical Address */
                        if ( _instance->deviceList[logicalAddress].m_isRequestRetry++ >= HDMICECSINK_REQUEST_MAX_RETRY )
                        {
                            LOGINFO("Max retry for REQUEST_PHISICAL_ADDRESS = %d", _instance->deviceList[logicalAddress].m_isRequestRetry);
                            _instance->deviceList[logicalAddress].update(PhysicalAddress(0xF,0xF,0xF,0xF));
                            _instance->deviceList[logicalAddress].update(DeviceType(DeviceType::RESERVED));
                            _instance->deviceList[logicalAddress].m_isRequestRetry = 0;
                        }
                    }
                        break;

                    case CECDeviceParams::REQUEST_CEC_VERSION :
                    {
                        /*Defaulting to 1.4*/
                        _instance->deviceList[logicalAddress].update(Version(Version::V_1_4));
                    }
                        break;

                    case CECDeviceParams::REQUEST_DEVICE_VENDOR_ID :
                    {
                        _instance->deviceList[logicalAddress].update(VendorID(0,0,0));
                    }
                        break;

                    case CECDeviceParams::REQUEST_OSD_NAME :    
                    {
                        if ( _instance->deviceList[logicalAddress].m_isRequestRetry++ >= HDMICECSINK_REQUEST_MAX_RETRY )
                        {
                            LOGINFO("Max retry for REQUEST_OSD_NAME = %d", _instance->deviceList[logicalAddress].m_isRequestRetry);
                            _instance->deviceList[logicalAddress].update(OSDName(""));
                            _instance->deviceList[logicalAddress].m_isRequestRetry = 0;
                        }
                    }
                        break;

                    case CECDeviceParams::REQUEST_POWER_STATUS :    
                    {
                        _instance->deviceList[logicalAddress].update(PowerStatus(PowerStatus::POWER_STATUS_NOT_KNOWN));
                    }
                        break;
                    default:
                        break;    
                }


                _instance->deviceList[logicalAddress].m_isRequested = CECDeviceParams::REQUEST_NONE;    
            }

            if( _instance->deviceList[logicalAddress].m_isRequested == CECDeviceParams::REQUEST_NONE)
            {
                return CECDeviceParams::REQUEST_DONE;
            }

            //LOGINFO("Request NOT Done");
            return CECDeviceParams::REQUEST_NOT_DONE;
        }

        void HdmiCecSinkImplementation::threadRun()
        {
            std::vector <int> connected;
            std::vector <int> disconnected;
            int logicalAddressRequested = LogicalAddress::UNREGISTERED + TEST_ADD;
            bool isExit = false;

            if(!HdmiCecSinkImplementation::_instance)
                    return;

                if(!(_instance->smConnection))
                    return;
               LOGINFO("Entering ThreadRun: _instance->m_pollThreadExit %d isExit %d _instance->m_pollThreadState %d  _instance->m_pollNextState %d",_instance->m_pollThreadExit,isExit,_instance->m_pollThreadState,_instance->m_pollNextState );
            _instance->m_sleepTime = HDMICECSINK_PING_INTERVAL_MS;

            while(1)
            {

                   if (_instance->m_pollThreadExit || isExit ){
                    LOGWARN("Thread Exits _instance->m_pollThreadExit %d isExit %d _instance->m_pollThreadState %d  _instance->m_pollNextState %d",_instance->m_pollThreadExit,isExit,_instance->m_pollThreadState,_instance->m_pollNextState );
                    break;
                }

                if ( _instance->m_pollNextState != POLL_THREAD_STATE_NONE )
                {
                    _instance->m_pollThreadState = _instance->m_pollNextState;
                    _instance->m_pollNextState = POLL_THREAD_STATE_NONE;
                }

                switch (_instance->m_pollThreadState)  {

                case POLL_THREAD_STATE_POLL :
                {
                    //LOGINFO("POLL_THREAD_STATE_POLL");
                    _instance->allocateLogicalAddress(DeviceType::TV);
                    if ( _instance->m_logicalAddressAllocated != LogicalAddress::UNREGISTERED)
                    {
                        try{
                            
                            logicalAddress = LogicalAddress(_instance->m_logicalAddressAllocated);
                            LibCCEC::getInstance().addLogicalAddress(logicalAddress);
                            _instance->smConnection->setSource(logicalAddress);
                            _instance->m_numberOfDevices = 0;
                            _instance->deviceList[_instance->m_logicalAddressAllocated].m_deviceType = DeviceType::TV;
                            _instance->deviceList[_instance->m_logicalAddressAllocated].m_isDevicePresent = true;
                                        _instance->deviceList[_instance->m_logicalAddressAllocated].update(physical_addr);
                            _instance->deviceList[_instance->m_logicalAddressAllocated].m_cecVersion = Version::V_1_4;
                            _instance->deviceList[_instance->m_logicalAddressAllocated].m_vendorID = appVendorId;
                            _instance->deviceList[_instance->m_logicalAddressAllocated].m_powerStatus = PowerStatus(powerState.load());
                            _instance->deviceList[_instance->m_logicalAddressAllocated].m_osdName = osdName.toString().c_str();
                            if(cecVersion == 2.0) {
                                _instance->deviceList[_instance->m_logicalAddressAllocated].m_cecVersion = Version::V_2_0;
                                _instance->smConnection->sendTo(LogicalAddress(LogicalAddress::BROADCAST),
                                                                    MessageEncoder().encode(ReportFeatures(Version::V_2_0,allDevicetype,rcProfile,deviceFeatures)), 500);
                            }
                            _instance->smConnection->addFrameListener(_instance->msgFrameListener);
                            _instance->smConnection->sendTo(LogicalAddress(LogicalAddress::BROADCAST), 
                                    MessageEncoder().encode(ReportPhysicalAddress(physical_addr, _instance->deviceList[_instance->m_logicalAddressAllocated].m_deviceType)), 100);

                            _instance->m_sleepTime = 0;
                            _instance->m_pollThreadState = POLL_THREAD_STATE_PING;
                        }
                        catch(InvalidStateException &e){
                            LOGWARN("InvalidStateException caught while allocated logical address. %s", e.what());
                            _instance->m_pollThreadState = POLL_THREAD_STATE_EXIT;
                        }
                        catch(IOException &e){
                            LOGWARN("IOException caught while allocated logical address. %s", e.what());
                            _instance->m_pollThreadState = POLL_THREAD_STATE_EXIT;
                        }
                        catch(...){
                            LOGWARN("Exception caught while allocated logical address.");
                            _instance->m_pollThreadState = POLL_THREAD_STATE_EXIT;
                        }
                    }
                    else
                    {
                        LOGINFO("Not able allocate Logical Address for TV");    
                        _instance->m_pollThreadState = POLL_THREAD_STATE_EXIT;
                    }
                }
                break;

                case POLL_THREAD_STATE_PING :
                {
                    //LOGINFO("POLL_THREAD_STATE_PING");
                    _instance->m_pollThreadState = POLL_THREAD_STATE_INFO;
                    connected.clear();
                    disconnected.clear();
                    _instance->pingDevices(connected, disconnected);

                    if ( disconnected.size() ){
                        for( unsigned int i=0; i< disconnected.size(); i++ )
                        {
                            LOGWARN("Disconnected Devices [%zu]", disconnected.size());
                            _instance->removeDevice(disconnected[i]);
                        }
                    }

                    if (connected.size()) {
                        LOGWARN("Connected Devices [%zu]", connected.size());
                        for( unsigned int i=0; i< connected.size(); i++ )
                        {
                            _instance->addDevice(connected[i]);
                            /* If new device is connected, then try to aquire the information */
                            _instance->m_pollThreadState = POLL_THREAD_STATE_INFO;
                            _instance->m_sleepTime = 0;
                        }
                    }
                    else
                    {
                        for(int i=0;i<LogicalAddress::UNREGISTERED + TEST_ADD;i++)
                        {
                            if(i != _instance->m_logicalAddressAllocated &&
                                _instance->deviceList[i].m_isDevicePresent &&
                                !_instance->deviceList[i].isAllUpdated() )
                            {
                                _instance->m_pollNextState = POLL_THREAD_STATE_INFO;
                                _instance->m_sleepTime = 0;
                            }
                        }
                        /* Check for any update required */
                        _instance->m_pollThreadState = POLL_THREAD_STATE_UPDATE;
                        _instance->m_sleepTime = 0;
                    }
                }
                break;

                case POLL_THREAD_STATE_INFO :
                {
                    //LOGINFO("POLL_THREAD_STATE_INFO");

                    if ( logicalAddressRequested == LogicalAddress::UNREGISTERED + TEST_ADD )
                    {
                        int i = 0;
                        for(;i<LogicalAddress::UNREGISTERED + TEST_ADD;i++)
                        {
                            if( i != _instance->m_logicalAddressAllocated &&
                                _instance->deviceList[i].m_isDevicePresent &&
                                !_instance->deviceList[i].isAllUpdated() )
                            {
                                //LOGINFO("POLL_THREAD_STATE_INFO -> request for %d", i);
                                logicalAddressRequested = i;
                                _instance->request(logicalAddressRequested);
                                _instance->m_sleepTime = HDMICECSINK_REQUEST_INTERVAL_TIME_MS;
                                break;
                            }
                        }

                        if ( i ==  LogicalAddress::UNREGISTERED)
                        {
                            /*So there is no update required, try to ping after some seconds*/
                            _instance->m_pollThreadState = POLL_THREAD_STATE_IDLE;        
                            _instance->m_sleepTime = 0;
                            //LOGINFO("POLL_THREAD_STATE_INFO -> state change to Ping", i);
                        }
                    }
                    else
                    {
                        /*So there is request sent for logical address, so wait and check the status */
                        if ( _instance->requestStatus(logicalAddressRequested) == CECDeviceParams::REQUEST_DONE )
                        {
                            logicalAddressRequested = LogicalAddress::UNREGISTERED;
                        }
                        else
                        {
                            _instance->m_sleepTime = HDMICECSINK_REQUEST_INTERVAL_TIME_MS;                            
                        }
                    }
                }
                break;

                /* updating the power status and if required we can add other information later*/
                case POLL_THREAD_STATE_UPDATE :
                {
                    //LOGINFO("POLL_THREAD_STATE_UPDATE");

                    for(int i=0;i<LogicalAddress::UNREGISTERED + TEST_ADD;i++)
                    {
                        if( i != _instance->m_logicalAddressAllocated &&
                            _instance->deviceList[i].m_isDevicePresent &&
                            _instance->deviceList[i].m_isPowerStatusUpdated )
                        {
                            std::chrono::duration<double,std::milli> elapsed = std::chrono::system_clock::now() - _instance->deviceList[i].m_lastPowerUpdateTime;

                            if ( elapsed.count() > HDMICECSINK_UPDATE_POWER_STATUS_INTERVA_MS )
                            {
                                _instance->deviceList[i].m_isPowerStatusUpdated = false;
                                _instance->m_pollNextState = POLL_THREAD_STATE_INFO;        
                                _instance->m_sleepTime = 0;
                            }
                        }
                    }

                    _instance->m_pollThreadState = POLL_THREAD_STATE_IDLE;        
                    _instance->m_sleepTime = 0;
                }
                break;

                case POLL_THREAD_STATE_IDLE :
                {
                    //LOGINFO("POLL_THREAD_STATE_IDLE");
                    _instance->m_sleepTime = HDMICECSINK_PING_INTERVAL_MS;
                    _instance->m_pollThreadState = POLL_THREAD_STATE_PING;
                }
                break;

                case POLL_THREAD_STATE_WAIT :
                {
                    /* Wait for Hdmi is connected, in case it disconnected */
                    //LOGINFO("19Aug2020-[01] -> POLL_THREAD_STATE_WAIT");
                    _instance->m_sleepTime = HDMICECSINK_WAIT_FOR_HDMI_IN_MS;

                    if ( _instance->m_isHdmiInConnected == true )
                    {
                        _instance->m_pollThreadState = POLL_THREAD_STATE_POLL;
                    }
                }
                break;

                case POLL_THREAD_STATE_EXIT :
                {
                    isExit = true;
                    _instance->m_sleepTime = 0;
                }
                break;
                }

                /* coverity[BAD_CHECK_OF_WAIT_COND : FALSE] */
                std::unique_lock<std::mutex> lk(_instance->m_pollExitMutex);
                if ( _instance->m_ThreadExitCV.wait_for(lk, std::chrono::milliseconds(_instance->m_sleepTime)) == std::cv_status::timeout )
                    continue;
                else
                    LOGINFO("Thread is going to Exit m_pollThreadExit %d\n", _instance->m_pollThreadExit );

            }
        }

        void HdmiCecSinkImplementation::allocateLAforTV()
        {
            bool gotLogicalAddress = false;
            int addr = LogicalAddress::TV;
            int i, j;
            if (!(_instance->smConnection))
                return;

            for (i = 0; i< HDMICECSINK_NUMBER_TV_ADDR; i++)
            {
                /* poll for TV logical address - retry 5 times*/
                for (j = 0; j < 5; j++)
                {
                    try {
                        smConnection->poll(LogicalAddress(addr), Throw_e());
                    }
                    catch(CECNoAckException &e )
                    {
                        LOGWARN("Poll caught %s \r\n",e.what());
                        gotLogicalAddress = true;
                        break;
                    }
                    catch(Exception &e)
                    {
                        LOGWARN("Poll caught %s \r\n",e.what());
                        usleep(250000);
                    }
                }
                if (gotLogicalAddress)
                {
                    break;
                }
                addr = LogicalAddress::SPECIFIC_USE;
            }

            const int allocatedAddress = gotLogicalAddress
                ? addr : LogicalAddress::UNREGISTERED;
            {
                std::lock_guard<std::mutex> wakeLock(_deferredWakeNotificationMutex);
                m_logicalAddressAllocated = allocatedAddress;
            }

            LOGWARN("Logical Address for TV 0x%x \r\n", allocatedAddress);
        }

        void HdmiCecSinkImplementation::allocateLogicalAddress(int deviceType)
        {
            if( deviceType == DeviceType::TV )
            {
                allocateLAforTV();                
            }
        }

        void HdmiCecSinkImplementation::CECEnable(void)
        {
            std::lock_guard<std::mutex> lock(m_enableMutex);
        JsonObject params;
            LOGINFO("Entered CECEnable");
            if (cecEnableStatus)
            {
                LOGWARN("CEC Already Enabled");
                return;
            }

            if(0 == libcecInitStatus)
            {
                try
                {
                    LibCCEC::getInstance().init("HdmiCecSinkImplementation");
                }
                catch(InvalidStateException &e){
                    LOGWARN("InvalidStateException caught in LibCCEC::init %s", e.what());
                }
                catch(IOException &e){
                    LOGWARN("IOException caught in LibCCEC::init %s", e.what());
                }
                catch(...){
                    LOGWARN("Exception caught in LibCCEC::init");
                }
            }
            libcecInitStatus++;

            //Acquire CEC Addresses
            _instance->getPhysicalAddress();

            Connection* connection = new Connection(LogicalAddress::UNREGISTERED,false,"ServiceManager::Connection::");
            if(!connection)
            {
                LOGERR("smConnection is NULL");
                return;
            }
            connection->open();
            {
                std::lock_guard<std::recursive_mutex> connectionLock(_connectionMutex);
                smConnection = connection;
                allocateLogicalAddress(DeviceType::TV);
                LOGINFO("logical address allocalted: %x  \n",m_logicalAddressAllocated);
                if (m_logicalAddressAllocated != LogicalAddress::UNREGISTERED)
                {
                    logicalAddress = LogicalAddress(m_logicalAddressAllocated);
                    LOGINFO(" add logical address  %x  \n",m_logicalAddressAllocated);
                    LibCCEC::getInstance().addLogicalAddress(logicalAddress);
                    smConnection->setSource(logicalAddress);
                }

                msgProcessor = new HdmiCecSinkProcessor(*smConnection);
                msgFrameListener = new HdmiCecSinkFrameListener(*msgProcessor);
            }

            LOGWARN("Start Thread %p", smConnection );
            m_pollThreadState = POLL_THREAD_STATE_POLL;
            m_pollNextState = POLL_THREAD_STATE_NONE;
            m_pollThreadExit = false;
            {
                std::lock_guard<std::mutex> lock(_deferredWakeNotificationMutex);
                ++_cecWakeSession;
                _tvInStandby = powerState.load() != DEVICE_POWER_STATE_ON;
                _cecShuttingDown = false;
                cecEnableStatus = true;
                m_pollThread = std::thread(threadRun);
            }

            params["cecEnable"] = string("true");
            std::list<Exchange::IHdmiCecSink::INotification*>::const_iterator index(_hdmiCecSinkNotifications.begin());
            while (index != _hdmiCecSinkNotifications.end()) {
                (*index)->ReportCecEnabledEvent("true");
                index++;
            }

            return;
        }

        void HdmiCecSinkImplementation::CECDisable(void)
        {
            invalidateWakeSession();
            std::lock_guard<std::mutex> lock(m_enableMutex);
            JsonObject params;
            LOGINFO("Entered CECDisable ");
            {
                std::lock_guard<std::mutex> wakeLock(_deferredWakeNotificationMutex);
                if (!cecEnableStatus) {
                    LOGWARN("CEC Already Disabled ");
                    return;
                }
            }
            invalidateWakeSession();

            if(m_currentArcRoutingState != ARC_STATE_ARC_TERMINATED)
            {
                stopArc();
                /* coverity[sleep : FALSE] */
                while (m_currentArcRoutingState != ARC_STATE_ARC_TERMINATED) {
                    usleep(500000);
                }
            }

            LOGINFO(" CECDisable ARC stopped ");
            {
                std::lock_guard<std::mutex> wakeLock(_deferredWakeNotificationMutex);
                cecEnableStatus = false;
            }
            if (smConnection != NULL)
            {
                LOGWARN("Stop Thread %p", smConnection );
                m_pollThreadExit = true;
                m_ThreadExitCV.notify_one();

                try
                {
                    if (m_pollThread.joinable())
                    {
                        LOGWARN("Join Thread %p", smConnection );
                        m_pollThread.join();
                    }
                }
                catch(const std::system_error& e)
                {
                    LOGERR("system_error exception in thread join %s", e.what());
                }
                catch(const std::exception& e)
                {
                    LOGERR("exception in thread join %s", e.what());
                }

                m_pollThreadState = POLL_THREAD_STATE_NONE;
                m_pollNextState = POLL_THREAD_STATE_NONE;

                LOGWARN("Deleted Thread %p", smConnection );

                std::lock_guard<std::recursive_mutex> connectionLock(_connectionMutex);
                smConnection->close();
                delete smConnection;
                smConnection = NULL;
            }

            {
                std::lock_guard<std::mutex> wakeLock(_deferredWakeNotificationMutex);
                m_logicalAddressAllocated = LogicalAddress::UNREGISTERED;
            }

            /* marking as intended*/
            /* coverity[MISSING_LOCK : FALSE] */
            m_currentArcRoutingState = ARC_STATE_ARC_TERMINATED;
            if (m_audioStatusDetectionTimer.isActive()){
                    m_audioStatusDetectionTimer.stop();
            }
            m_isAudioStatusInfoUpdated = false;
            m_audioStatusReceived = false;
            m_audioStatusTimerStarted = false;
            LOGINFO("CEC Disabled, reset the audio status info. m_isAudioStatusInfoUpdated :%d, m_audioStatusReceived :%d, m_audioStatusTimerStarted:%d ", m_isAudioStatusInfoUpdated,m_audioStatusReceived,m_audioStatusTimerStarted);

            for(int i=0; i< 16; i++)
            {
                if (_instance->deviceList[i].m_isDevicePresent)
                {
                _instance->deviceList[i].clear();
                }
            }

            if(1 == libcecInitStatus)
            {
                try
                {
                   LibCCEC::getInstance().term();
                }
                catch(InvalidStateException &e){
                    LOGWARN("InvalidStateException caught in LibCCEC::term %s", e.what());
                }
                catch(IOException &e){
                    LOGWARN("IOException caught in LibCCEC::term %s", e.what());
                }
                catch(...){
                    LOGWARN("Exception caught in LibCCEC::term");
                }

                libcecInitStatus--;
                LOGWARN("CEC Disabled %d",libcecInitStatus); 

                params["cecEnable"] = string("false");
                std::list<Exchange::IHdmiCecSink::INotification*>::const_iterator index(_hdmiCecSinkNotifications.begin());
                while (index != _hdmiCecSinkNotifications.end()) {
                    (*index)->ReportCecEnabledEvent("false");
                    index++;
                }
            }
            return;
        }


        void HdmiCecSinkImplementation::getPhysicalAddress()
        {
            LOGINFO("Entered getPhysicalAddress ");

            uint32_t physAddress = 0x0F0F0F0F;

            try {
                    LibCCEC::getInstance().getPhysicalAddress(&physAddress);
                    physical_addr = {(uint8_t)((physAddress >> 24) & 0xFF),(uint8_t)((physAddress >> 16) & 0xFF),(uint8_t) ((physAddress >> 8)  & 0xFF),(uint8_t)((physAddress) & 0xFF)};
                    LOGINFO("getPhysicalAddress: physicalAddress: %s ", physical_addr.toString().c_str());
            }
            catch (const std::exception& e)
            {
                LOGWARN("exception caught from getPhysicalAddress");
            }
            return;
        }

        bool HdmiCecSinkImplementation::getEnabled()
        {


            LOGINFO("getEnabled :%d ",cecEnableStatus.load());
            if(true == cecEnableStatus.load())
                return true;
            else
                return false;
        }

        bool HdmiCecSinkImplementation::getAudioDeviceConnectedStatus()
        {
            LOGINFO("getAudioDeviceConnectedStatus :%d ", hdmiCecAudioDeviceConnected);
            if(true == hdmiCecAudioDeviceConnected)
                return true;
            else
                return false;
        }
        //Arc Routing related  functions
        void HdmiCecSinkImplementation::startArc()
        {
           if ( cecEnableStatus != true  )
           {
              LOGINFO("Initiate_Arc Cec is disabled-> EnableCEC first");
          return;
           }
           if(!HdmiCecSinkImplementation::_instance)
            return;

           // Coverity fix: Protect m_currentArcRoutingState read with mutex to prevent data race
           // The mutex ensures thread-safe access to the shared arc routing state variable
             {
                 std::lock_guard<std::mutex> lock(m_arcRoutingStateMutex);
                 LOGINFO("Current ARC State : %d\n", m_currentArcRoutingState);
             }

        _instance->requestArcInitiation();

          // start initiate ARC timer 3 sec
            if (m_arcStartStopTimer.isActive())
            {
                m_arcStartStopTimer.stop();
            }
            m_arcstarting = true;
            m_arcStartStopTimer.start((HDMISINK_ARC_START_STOP_MAX_WAIT_MS)); 

        }
        void  HdmiCecSinkImplementation::requestArcInitiation()
        {
      {
           std::lock_guard<std::mutex> lock(m_arcRoutingStateMutex);
           m_currentArcRoutingState = ARC_STATE_REQUEST_ARC_INITIATION;
      }
          LOGINFO("requestArcInitiation release sem");
          _instance->m_semSignaltoArcRoutingThread.release();

        }
        void HdmiCecSinkImplementation::stopArc()
        {
            if ( cecEnableStatus != true  )
            {
              LOGINFO("Initiate_Arc Cec is disabled-> EnableCEC first");
          return;
            }
            if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }
            // Coverity fix: Protect m_currentArcRoutingState read with mutex to prevent data race
            // The mutex ensures thread-safe access to the shared arc routing state variable
            {
            std::lock_guard<std::mutex> lock(m_arcRoutingStateMutex);
                if(m_currentArcRoutingState == ARC_STATE_REQUEST_ARC_TERMINATION || m_currentArcRoutingState == ARC_STATE_ARC_TERMINATED)  
                {
                    LOGINFO("ARC is either Termination  in progress or already Terminated");
                    return;
                }
            }

           _instance->requestArcTermination();
           /* start a timer for 3 sec to get the desired ARC_STATE_ARC_TERMINATED */
           if (m_arcStartStopTimer.isActive())
            {
                m_arcStartStopTimer.stop();
            }
            /* m_arcstarting = true means starting the ARC start timer ,false means ARC stopping timer*/
            m_arcstarting = false; 
            m_arcStartStopTimer.start((HDMISINK_ARC_START_STOP_MAX_WAIT_MS));


        }
        void HdmiCecSinkImplementation::requestArcTermination()
        {  
      {
           std::lock_guard<std::mutex> lock(m_arcRoutingStateMutex);
           m_currentArcRoutingState = ARC_STATE_REQUEST_ARC_TERMINATION;
      }
           LOGINFO("requestArcTermination release sem");
           _instance->m_semSignaltoArcRoutingThread.release();

       }      

    void  HdmiCecSinkImplementation::Process_InitiateArc()
        {
            JsonObject params;

            LOGINFO("Command: INITIATE_ARC \n");

            if(!HdmiCecSinkImplementation::_instance)
        return;

        //DD: Check cecSettingEnabled to prevent race conditions which gives immediate UI setting status
        //Initiate ARC message may come from AVR/Soundbar while CEC disable is in-progress
            if ( cecSettingEnabled != true  )
            {
              LOGINFO("Process InitiateArc from Audio device: Cec is disabled-> EnableCEC first");
              return;
            }

            // Coverity fix: Protect m_currentArcRoutingState read with mutex to prevent data race
            // The mutex ensures thread-safe access to the shared arc routing state variable
            {
                std::lock_guard<std::mutex> lock(_instance->m_arcRoutingStateMutex);
                LOGINFO("Got : INITIATE_ARC  and current Arcstate is %d\n",_instance->m_currentArcRoutingState);
            }
            if (m_arcStartStopTimer.isActive())
            {
               m_arcStartStopTimer.stop();
            }
        const int currentPowerState = powerState.load();
        if (currentPowerState == DEVICE_POWER_STATE_ON ) {
            LOGINFO("Notifying Arc Initiation event as power state is %s", currentPowerState ? "Off" : "On");
            std::lock_guard<std::mutex> lock(_instance->m_arcRoutingStateMutex);
            _instance->m_currentArcRoutingState = ARC_STATE_ARC_INITIATED;

            _instance->m_semSignaltoArcRoutingThread.release();
            LOGINFO("Got : ARC_INITIATED  and notify Device setting");
            std::list<Exchange::IHdmiCecSink::INotification*>::const_iterator index(_hdmiCecSinkNotifications.begin());
            while (index != _hdmiCecSinkNotifications.end()) {
                (*index)->ArcInitiationEvent("success");
                index++;
        }
        } else {
        LOGINFO("Not notifying Arc Initiation event as power state is %s", currentPowerState ? "Off" : "On");
        }

       }
       void HdmiCecSinkImplementation::Process_TerminateArc()
       {
            JsonObject params;

            // Coverity fix: Protect m_currentArcRoutingState read with mutex to prevent data race
            // The mutex ensures thread-safe access to the shared arc routing state variable
            {
                std::lock_guard<std::mutex> lock(HdmiCecSinkImplementation::_instance->m_arcRoutingStateMutex);
                LOGINFO("Command: TERMINATE_ARC current arc state %d \n",HdmiCecSinkImplementation::_instance->m_currentArcRoutingState);
            }
            if (m_arcStartStopTimer.isActive())
            {
                  m_arcStartStopTimer.stop();
            }
            std::lock_guard<std::mutex> lock(m_arcRoutingStateMutex);
            HdmiCecSinkImplementation::_instance->m_currentArcRoutingState = ARC_STATE_ARC_TERMINATED;
            _instance->m_semSignaltoArcRoutingThread.release();

            // trigger callback to Device setting informing to TERMINATE_ARC
            LOGINFO("Got : ARC_TERMINATED  and notify Device setting");
            std::list<Exchange::IHdmiCecSink::INotification*>::const_iterator index(_hdmiCecSinkNotifications.begin());
            while (index != _hdmiCecSinkNotifications.end()) {
                (*index)->ArcTerminationEvent("success");
                index++;
            }
        }

        int HdmiCecSinkImplementation::getUIKeyCode(int keyCode)
        {
            switch (keyCode)
            {
                case VOLUME_UP:   return UICommand::UI_COMMAND_VOLUME_UP;
                case VOLUME_DOWN: return UICommand::UI_COMMAND_VOLUME_DOWN;
                case MUTE:        return UICommand::UI_COMMAND_MUTE;
                case UP:          return UICommand::UI_COMMAND_UP;
                case DOWN:        return UICommand::UI_COMMAND_DOWN;
                case LEFT:        return UICommand::UI_COMMAND_LEFT;
                case RIGHT:       return UICommand::UI_COMMAND_RIGHT;
                case SELECT:      return UICommand::UI_COMMAND_SELECT;
                case HOME:        return UICommand::UI_COMMAND_HOME;
                case BACK:        return UICommand::UI_COMMAND_BACK;
                case NUMBER_0:    return UICommand::UI_COMMAND_NUM_0;
                case NUMBER_1:    return UICommand::UI_COMMAND_NUM_1;
                case NUMBER_2:    return UICommand::UI_COMMAND_NUM_2;
                case NUMBER_3:    return UICommand::UI_COMMAND_NUM_3;
                case NUMBER_4:    return UICommand::UI_COMMAND_NUM_4;
                case NUMBER_5:    return UICommand::UI_COMMAND_NUM_5;
                case NUMBER_6:    return UICommand::UI_COMMAND_NUM_6;
                case NUMBER_7:    return UICommand::UI_COMMAND_NUM_7;
                case NUMBER_8:    return UICommand::UI_COMMAND_NUM_8;
                case NUMBER_9:    return UICommand::UI_COMMAND_NUM_9;
                default:
                    return KEY_UNSUPPORTED; // Unsupported key
            }
        }
     
        void HdmiCecSinkImplementation::threadSendKeyEvent()
        {
            if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }

            SendKeyInfo keyInfo = {-1,-1};

            while(!_instance->m_sendKeyEventThreadExit)
            {
                int uikey = KEY_UNSUPPORTED;
                keyInfo.logicalAddr = -1;
                keyInfo.keyCode = -1;
                {
                    // Wait for a message to be added to the queue
                    std::unique_lock<std::mutex> lk(_instance->m_sendKeyEventMutex);
                    _instance->m_sendKeyCV.wait(lk, []{return (_instance->m_sendKeyEventThreadRun == true);});
                }

                if (_instance->m_sendKeyEventThreadExit == true)
                {
                    LOGINFO(" threadSendKeyEvent Exiting");
                    _instance->m_sendKeyEventThreadRun = false;
                    break;
                }

                if (_instance->m_SendKeyQueue.empty()) {
                    _instance->m_sendKeyEventThreadRun = false;
                    continue;
                }

                keyInfo = _instance->m_SendKeyQueue.front();
                _instance->m_SendKeyQueue.pop();

                uikey = _instance->getUIKeyCode(keyInfo.keyCode);

                if (uikey != KEY_UNSUPPORTED)
                {
                    if(keyInfo.UserControl == "sendUserControlPressed" )
                    {
                        LOGINFO("sendUserControlPressed : logical addr:0x%x keyCode: 0x%x  queue size :%zu \n",keyInfo.logicalAddr,keyInfo.keyCode,_instance->m_SendKeyQueue.size());
                        _instance->sendUserControlPressed(keyInfo.logicalAddr,uikey);                        
                    }
                    else if(keyInfo.UserControl == "sendUserControlReleased")
                    {
                        LOGINFO("sendUserControlReleased : logical addr:0x%x  queue size :%zu \n",keyInfo.logicalAddr,_instance->m_SendKeyQueue.size());
                        _instance->sendUserControlReleased(keyInfo.logicalAddr);
                    }
                    else
                    {
                        LOGINFO("sendKeyPressEvent : logical addr:0x%x keyCode: 0x%x  queue size :%zu \n",keyInfo.logicalAddr,keyInfo.keyCode,_instance->m_SendKeyQueue.size());
                        _instance->sendKeyPressEvent(keyInfo.logicalAddr,uikey);
                        _instance->sendKeyReleaseEvent(keyInfo.logicalAddr);
                    }
                }
                else
                {
                    LOGINFO("Unsupported Key code : 0x%x", keyInfo.keyCode);
                }

                if((_instance->m_SendKeyQueue.size()<=1 || (_instance->m_SendKeyQueue.size() % 2 == 0)) && ((keyInfo.keyCode == VOLUME_UP) || (keyInfo.keyCode == VOLUME_DOWN) || (keyInfo.keyCode == MUTE)) )
                    {
                        if(keyInfo.keyCode == MUTE)
                    {
                        _instance->sendGiveAudioStatusMsg();
                    }
                    else
                    {
                        LOGINFO("m_isAudioStatusInfoUpdated :%d, m_audioStatusReceived :%d, m_audioStatusTimerStarted:%d ",_instance->m_isAudioStatusInfoUpdated,_instance->m_audioStatusReceived,_instance->m_audioStatusTimerStarted);
                        if (!_instance->m_isAudioStatusInfoUpdated)
                        {
                            if ( !(_instance->m_audioStatusDetectionTimer.isActive()))
                            {
                                LOGINFO("Audio status info not updated. Starting the Timer!");
                                _instance->m_audioStatusTimerStarted = true;
                                _instance->m_audioStatusDetectionTimer.start((HDMICECSINK_UPDATE_AUDIO_STATUS_INTERVAL_MS));
                            }
                            LOGINFO("m_isAudioStatusInfoUpdated :%d, m_audioStatusReceived :%d, m_audioStatusTimerStarted:%d ", _instance->m_isAudioStatusInfoUpdated,_instance->m_audioStatusReceived,_instance->m_audioStatusTimerStarted);
                        }
                        else
                        {
                            if (!_instance->m_audioStatusReceived){
                                _instance->sendGiveAudioStatusMsg();
                            }
                        }
                    }
                }
            }//while(!_instance->m_sendKeyEventThreadExit)
        }//threadSendKeyEvent

        void HdmiCecSinkImplementation::audioStatusTimerFunction()
        {
            m_audioStatusTimerStarted = false;
            m_isAudioStatusInfoUpdated = true;
            LOGINFO("Timer Expired. Requesting the AudioStatus since not received.\n");
            sendGiveAudioStatusMsg();
            LOGINFO("m_isAudioStatusInfoUpdated :%d, m_audioStatusReceived :%d, m_audioStatusTimerStarted:%d ", m_isAudioStatusInfoUpdated,m_audioStatusReceived,m_audioStatusTimerStarted);
        }


        void HdmiCecSinkImplementation::threadArcRouting()
        {
        bool isExit = false;
        uint32_t currentArcRoutingState;

        if(!HdmiCecSinkImplementation::_instance)
            {
               return;
            }

        LOGINFO("Running threadArcRouting");
        _instance->getHdmiArcPortID();

            while(1)
            {

            _instance->m_semSignaltoArcRoutingThread.acquire();



        { 
                   LOGINFO(" threadArcRouting Got semaphore"); 
            std::lock_guard<std::mutex> lock(_instance->m_arcRoutingStateMutex);

           currentArcRoutingState = _instance->m_currentArcRoutingState;

           LOGINFO(" threadArcRouting  Got Sem arc state %d",currentArcRoutingState);
        }       

          switch (currentArcRoutingState) 
          {   

                 case ARC_STATE_REQUEST_ARC_INITIATION :
                             { 

                                 _instance->systemAudioModeRequest();
                 _instance->Send_Request_Arc_Initiation_Message();

                 }
                      break;
                case ARC_STATE_ARC_INITIATED :
                {
                   _instance->Send_Report_Arc_Initiated_Message();
                     }
                 break;
                case ARC_STATE_REQUEST_ARC_TERMINATION :
                {

                   _instance->Send_Request_Arc_Termination_Message();

                }
                   break;
                case ARC_STATE_ARC_TERMINATED :
                {
                  _instance->Send_Report_Arc_Terminated_Message();
                }
                   break;
                case ARC_STATE_ARC_EXIT :
                {
                isExit = true;
                }
                break;
             }

             if (isExit == true)
             {  
             LOGINFO(" threadArcRouting EXITing"); 
                 break;
              }
            }//while(1)
        }//threadArcRouting

        void HdmiCecSinkImplementation::Send_Request_Arc_Initiation_Message()
    {
           if(!HdmiCecSinkImplementation::_instance)
         return;
           std::lock_guard<std::recursive_mutex> connectionLock(_instance->_connectionMutex);
           if(!(_instance->smConnection))
               return;
          LOGINFO(" Send_Request_Arc_Initiation_Message ");
           _instance->smConnection->sendTo(LogicalAddress::AUDIO_SYSTEM,MessageEncoder().encode(RequestArcInitiation()), 1000);

        }
        void HdmiCecSinkImplementation::Send_Report_Arc_Initiated_Message()
        {   
            if(!HdmiCecSinkImplementation::_instance)
        return;
            std::lock_guard<std::recursive_mutex> connectionLock(_instance->_connectionMutex);
            if(!(_instance->smConnection))
               return;
            _instance->smConnection->sendTo(LogicalAddress::AUDIO_SYSTEM,MessageEncoder().encode(ReportArcInitiation()), 1000);

        }
        void HdmiCecSinkImplementation::Send_Request_Arc_Termination_Message()
        {

            if(!HdmiCecSinkImplementation::_instance)
         return;
            std::lock_guard<std::recursive_mutex> connectionLock(_instance->_connectionMutex);
            if(!(_instance->smConnection))
               return;
            _instance->smConnection->sendTo(LogicalAddress::AUDIO_SYSTEM,MessageEncoder().encode(RequestArcTermination()), 1000);
        }

       void HdmiCecSinkImplementation::Send_Report_Arc_Terminated_Message()
       {
            if(!HdmiCecSinkImplementation::_instance)
        return;
            std::lock_guard<std::recursive_mutex> connectionLock(_instance->_connectionMutex);
            if(!(_instance->smConnection))
               return;
           _instance->smConnection->sendTo(LogicalAddress::AUDIO_SYSTEM,MessageEncoder().encode(ReportArcTermination()), 1000);

       }

      void HdmiCecSinkImplementation::getHdmiArcPortID()
      {
         int portId = -1;
         dsError_t error = device::HdmiInput::getInstance().getHDMIARCPortId(portId);
         if (dsERR_NONE == error)
         {
             LOGINFO("HDMI ARC port ID HdmiArcPortID[%d]", portId);
             HdmiArcPortID = portId;
         }
         else
         {
             LOGWARN("getHDMIARCPortId failed");
         }
      }

      void HdmiCecSinkImplementation::getCecVersion()
      {
      RFC_ParamData_t param = {0};
          WDMP_STATUS status = getRFCParameter((char*)"thunderapi", TR181_HDMICECSINK_CEC_VERSION, &param);
      if(WDMP_SUCCESS == status && param.type == WDMP_STRING) {
             LOGINFO("CEC Version from RFC = [%s] \n", param.value);
             cecVersion = atof(param.value);
          }
      else {
         LOGINFO("Error while fetching CEC Version from RFC ");
      }
      }

      void HdmiCecSinkImplementation::SendKeyReleaseMsgEvent(const int logicalAddress)
       {
           std::list<Exchange::IHdmiCecSink::INotification*>::const_iterator index(_hdmiCecSinkNotifications.begin());
           while (index != _hdmiCecSinkNotifications.end()) {
               (*index)->OnKeyReleaseEvent(logicalAddress);
               index++;
           }
       }

       void HdmiCecSinkImplementation::SendKeyPressMsgEvent(const int logicalAddress,const int keyCode)
       {
           std::list<Exchange::IHdmiCecSink::INotification*>::const_iterator index(_hdmiCecSinkNotifications.begin());
              while (index != _hdmiCecSinkNotifications.end()) {
                (*index)->OnKeyPressEvent(logicalAddress,keyCode);
                index++;
              }
       }
    } // namespace Plugin
} // namespace WPEFramework
