#pragma once

#include "radapter/radapter.hpp"

#include <cstdint>
#include <cstring>
#include <memory_resource>
#include <stdexcept>
#include <string>
#include <json_view/alloc.hpp>

#include "rosidl_typesupport_introspection_cpp/message_introspection.hpp"
#include "rosidl_typesupport_introspection_cpp/field_types.hpp"


namespace ros_introspection = rosidl_typesupport_introspection_cpp;

static radapter::Value extract_field(lua_State* L, const void* field_ptr, uint8_t type_id);
static void pack_field(void* field_ptr, uint8_t type_id, const radapter::Value& value);

static radapter::Value ros_to_value(lua_State* L, const void* msg, const ros_introspection::MessageMembers* typesupport)
{
    using namespace radapter;
    Value message_map = Value::Map(L);

    for (uint32_t i = 0; i < typesupport->member_count_; ++i) {
        const auto& member = typesupport->members_[i];
        const void* member_ptr = static_cast<const uint8_t*>(msg) + member.offset_;
        std::string field_name(member.name_);

        if (member.is_array_) {
            Value list = Value::List(L);
            size_t array_size = 0;

            if (member.size_function) {
                array_size = member.size_function(member_ptr);
            } else {
                array_size = member.array_size_;
            }

            for (size_t j = 0; j < array_size; ++j) {
                if (!member.get_const_function) {
                    Raise("Array accessor functions missing for field: {}", field_name);
                }
                const void* element_ptr = member.get_const_function(member_ptr, j);

                if (member.type_id_ == ros_introspection::ROS_TYPE_MESSAGE) {
                    auto sub_members = static_cast<const ros_introspection::MessageMembers*>(member.members_->data);
                    list.Append(ros_to_value(L, element_ptr, sub_members));
                } else {
                    list.Append(extract_field(L, element_ptr, member.type_id_));
                }
            }
            message_map.Set(field_name, list);
        }
        else if (member.type_id_ == ros_introspection::ROS_TYPE_MESSAGE) {
            auto sub_members = static_cast<const ros_introspection::MessageMembers*>(member.members_->data);
            message_map.Set(field_name, ros_to_value(L, member_ptr, sub_members));
        }
        else {
            message_map.Set(field_name, extract_field(L, member_ptr, member.type_id_));
        }
    }

    return message_map;
}

static radapter::Value extract_field(lua_State* L, const void* field_ptr, uint8_t type_id)
{
    using namespace radapter;
    switch (type_id) {
        case ros_introspection::ROS_TYPE_BOOLEAN: return Value::From(L, *static_cast<const bool*>(field_ptr));
        case ros_introspection::ROS_TYPE_BYTE:    return Value::From(L, *static_cast<const uint8_t*>(field_ptr));
        case ros_introspection::ROS_TYPE_CHAR:    return Value::From(L, *static_cast<const int8_t*>(field_ptr));
        case ros_introspection::ROS_TYPE_FLOAT:   return Value::From(L, *static_cast<const float*>(field_ptr));
        case ros_introspection::ROS_TYPE_DOUBLE:  return Value::From(L, *static_cast<const double*>(field_ptr));
        case ros_introspection::ROS_TYPE_INT8:    return Value::From(L, *static_cast<const int8_t*>(field_ptr));
        case ros_introspection::ROS_TYPE_UINT8:   return Value::From(L, *static_cast<const uint8_t*>(field_ptr));
        case ros_introspection::ROS_TYPE_INT16:   return Value::From(L, *static_cast<const int16_t*>(field_ptr));
        case ros_introspection::ROS_TYPE_UINT16:  return Value::From(L, *static_cast<const uint16_t*>(field_ptr));
        case ros_introspection::ROS_TYPE_INT32:   return Value::From(L, *static_cast<const int32_t*>(field_ptr));
        case ros_introspection::ROS_TYPE_UINT32:  return Value::From(L, *static_cast<const uint32_t*>(field_ptr));
        case ros_introspection::ROS_TYPE_INT64:   return Value::From(L, *static_cast<const int64_t*>(field_ptr));
        case ros_introspection::ROS_TYPE_UINT64:  return Value::From(L, *static_cast<const uint64_t*>(field_ptr));
        case ros_introspection::ROS_TYPE_STRING: {
            const auto* str = static_cast<const std::string*>(field_ptr);
            return Value::From(L, *str);
        }
        default: return Value(L);
    }
}

static void value_to_ros(void* ros_msg, const radapter::Value& msg, const ros_introspection::MessageMembers* typesupport)
{
    using namespace radapter;
    for (uint32_t i = 0; i < typesupport->member_count_; ++i) {
        const auto& member = typesupport->members_[i];
        void* member_ptr = static_cast<uint8_t*>(ros_msg) + member.offset_;
        std::string field_name(member.name_);

        Value field_val = msg.Get(field_name);
        if (field_val.IsNil()) continue;

        if (member.is_array_) {
            if (!field_val.IsTable()) continue;
            if (!field_val.IsEmptyTable() && !field_val.IsList()) continue;
            std::vector<Value> items;
            if (!field_val.IsEmptyTable()) {
                items = field_val.Items();
            }
            size_t target_size = items.size();

            if (member.resize_function) {
                member.resize_function(member_ptr, target_size);
            }

            for (size_t j = 0; j < target_size; ++j) {
                void* element_ptr = member.get_function(member_ptr, j);

                if (member.type_id_ == ros_introspection::ROS_TYPE_MESSAGE) {
                    auto sub_members = static_cast<const ros_introspection::MessageMembers*>(member.members_->data);
                    value_to_ros(element_ptr, items[j], sub_members);
                } else {
                    pack_field(element_ptr, member.type_id_, items[j]);
                }
            }
        }
        else if (member.type_id_ == ros_introspection::ROS_TYPE_MESSAGE) {
            auto sub_members = static_cast<const ros_introspection::MessageMembers*>(member.members_->data);
            value_to_ros(member_ptr, field_val, sub_members);
        }
        else {
            pack_field(member_ptr, member.type_id_, field_val);
        }
    }
}

static void pack_field(void* field_ptr, uint8_t type_id, const radapter::Value& value)
{
    switch (type_id) {
        case ros_introspection::ROS_TYPE_BOOLEAN: *static_cast<bool*>(field_ptr) = value.get<bool>(); break;
        case ros_introspection::ROS_TYPE_BYTE:    *static_cast<uint8_t*>(field_ptr) = value.get<uint8_t>(); break;
        case ros_introspection::ROS_TYPE_CHAR:    *static_cast<int8_t*>(field_ptr) = value.get<int8_t>(); break;
        case ros_introspection::ROS_TYPE_FLOAT:   *static_cast<float*>(field_ptr) = value.get<float>(); break;
        case ros_introspection::ROS_TYPE_DOUBLE:  *static_cast<double*>(field_ptr) = value.get<double>(); break;
        case ros_introspection::ROS_TYPE_INT8:    *static_cast<int8_t*>(field_ptr) = value.get<int8_t>(); break;
        case ros_introspection::ROS_TYPE_UINT8:   *static_cast<uint8_t*>(field_ptr) = value.get<uint8_t>(); break;
        case ros_introspection::ROS_TYPE_INT16:   *static_cast<int16_t*>(field_ptr) = value.get<int16_t>(); break;
        case ros_introspection::ROS_TYPE_UINT16:  *static_cast<uint16_t*>(field_ptr) = value.get<uint16_t>(); break;
        case ros_introspection::ROS_TYPE_INT32:   *static_cast<int32_t*>(field_ptr) = value.get<int32_t>(); break;
        case ros_introspection::ROS_TYPE_UINT32:  *static_cast<uint32_t*>(field_ptr) = value.get<uint32_t>(); break;
        case ros_introspection::ROS_TYPE_INT64:   *static_cast<int64_t*>(field_ptr) = value.get<int64_t>(); break;
        case ros_introspection::ROS_TYPE_UINT64:  *static_cast<uint64_t*>(field_ptr) = value.get<uint64_t>(); break;
        case ros_introspection::ROS_TYPE_STRING: {
            auto* str = static_cast<std::string*>(field_ptr);
            *str = value.get<std::string>();
            break;
        }
        default: break;
    }
}
